# Animation Studio: in-engine character animation (the me.animation.studio package)

Design note for **Animation Studio**, the engine's main tool for making and editing character animation: skinned
meshes with a rig, posed by dragging limbs with configurable joint constraints, keyed on a timeline with editable
interpolation curves, with imported animation converted into editable keys by default. The goal is that a game made with the
engine can be animated in the engine, not in Blender or Maya.

It builds on what `me.animation` already has ([animation-editing.md](animation-editing.md), stages 0–8). This note
lists what exists, what is missing, the decisions, the formats, the UI and the stages. Status: **approved 2026-12-20, stage 1 in progress.**

---

## 1. Starting state (checked in the code, me.animation 0.5.1)

A lot of what Animation Studio needs is already there. It is spread over several windows and built for "doors and
lamps" as much as for characters.

| Area | What exists | Where |
|---|---|---|
| Skeleton | `.skel`: bones (name, parent, rest, inverse bind, bounds). One kind of skeleton; no humanoid/generic type. | `Skeleton.h` |
| Humanoid | A 22-bone humanoid description (`Humanoid`), detected by name (Mixamo, UE, Rigify, VRM, CMU) or set by hand; stored in the model's `.meta`, editor only. Layer mask presets detect it again by name at run time. | `Retarget.h` |
| Clips | `.clip` source (JSON): bone and component-field tracks, curves with Hermite keys (`constant` / `linear` / `cubic`, tangent modes `clamped` / `auto` / `free` / `broken`, weights), events, markers. Compiled to `.anim` v3 (sampled at 30/60 Hz). Euler rotations (unwrapped) or quaternion tracks. | `ClipSource.h`, `AnimationClip.h` |
| Imported clips | The model importer samples every take at 30 Hz into `Library/Imported/<id>.anim`. "Extract as clip" turns one into a `.clip` (a key per frame, then key reduction). Correction layers (`base`) keep edits over an imported clip across reimports. | `ModelImporter.cpp`, `ClipTools.h` |
| Posing | Animation window, Pose panel: bones as solids in the Scene view, a click selects, rotate/move gizmo, IK by moving the end bone (2 bones: two-bone with a pole, 3–6: FABRIK), pins (a bone stays in world space while others move), copy/paste/mirror pose, mirror clip, onion skin (skeleton lines), bone trajectories, a pose library. **No joint limits** of any kind: IK bends elbows backwards if the target asks for it. | `AnimationWindowPose.cpp`, `IkSolvers.h`, `PoseTools.h` |
| Timeline | Dopesheet (box select, move, scale, copy/paste, snap), curve editor (tangents, weights, normalize, fit), record / auto-key, events lane, preview loop range. | `AnimationWindow.cpp`, `editor/include/me/editor/Timeline.h`, `CurveEditor.h` |
| Clean-up | Key reduction, smoothing, loop repair, trim, retime, foot contacts, bake layer. | `ClipTools.h` |
| Retargeting | Names / humanoid / chains, BVH import, Retarget window, results as `.clip`. | `Retarget.h`, `RetargetWindow.cpp` |
| Playback | `AnimationPlayer` (cross-fade `fade`), animator controllers with blend trees, layers, masks, additive clips. Transitions are **cross-fades** only. | `AnimationSystem.cpp`, `AnimatorController.h` |
| Run-time IK | `AnimationIk` (4 goals: two-bone, FABRIK, CCD, aim), `AnimationAim` for actions. No limits either. | `RuntimeIk.h` |
| Previews | Animation Preview window with its own `SceneRenderer`, inspector previews. No semi-transparent ("ghost") skinned mesh in the renderer. | `PreviewWindow.cpp`, `PosePreview.cpp` |

**What is missing for character animation done in the engine:**

1. A **rig**: which bones are animated through which controls, joint limits, IK/FK chains, pole vectors, foot roll, look-at,
   props changing hands (space switching). Today a "rig" is just the skeleton.
2. **Constraint-aware posing**: dragging a hand moves the arm within the elbow's hinge and the shoulder's cone; dragging the
   hips keeps planted feet; full-body pulls (drag the hand far and the spine follows).
3. **A body region per clip** ("what part of the body this animation is about"), used by layers and blending.
4. **Continuity between clips**: a clip that starts from wherever the previous one ended (section 2.6).
5. **Blocking-to-spline workflow** tools animators expect: stepped preview, breakdown (tween) slider, ease presets, retime
   by dragging, per-region summary rows, ghost meshes.
6. **Import as the default path into editable keys** (Kamil, 2026-12-20: "it should be the engine's main animation
   solution; imported animations could convert to it by default").
7. A **single workspace**: today the Animation, Animation Preview, Pose Library and Retarget windows are separate.

---

## 2. Key decisions

### 2.1 Package: `me.animation.studio` (editor), run-time parts in `me.animation`

* **`me.animation.studio`** is a new, enabled-by-default, editor-only package with the Animation Studio workspace, the
  rig editor, constraint-aware posing and the import conversion. The current Animation window, Pose Library window and
  Animation Preview window **move into it** (they become panels of the Studio), so there is one place to edit clips, not
  two. `me.animation` keeps the run time, the importers' data, the Animator window and the Retarget window (which the Studio
  also opens as a panel).
* Anything a running game needs goes into **`me.animation`**: the rig's constraint solver (run-time IK should respect the same
  limits), the humanoid description in `.skel`, inertialized transitions, clip regions. Rule of thumb: the Studio writes
  files; `me.animation` reads and plays them.
* Why not keep everything in `me.animation`: its editor library is already ~7,000 lines over 9 windows; a character
  animation workspace roughly doubles that, and the package split matches the repository rule "new functionality goes into a
  package". Why not a fully separate tool with its own clip format: one clip format (`.clip` → `.anim`) means everything
  the Studio makes plays through `AnimationPlayer`, blend trees and controllers with no conversion.
* Packages' editor libraries link the editor libraries of their dependencies (`cmake/Packages.cmake`), so the Studio
  can use the posing, preview and clip-document code that stays in `me.animation`'s editor library through a small header set
  (`packages/me.animation/editor/include/me/animation/editor/`).

### 2.2 Skeleton model: one skeleton, an optional humanoid profile, and a rig on top

Unity's Generic/Humanoid split exists mostly because Humanoid converts clips into a muscle space for retargeting at run time.
That costs precision (hands and feet drift, fingers are simplified) and the engine already retargets **offline** into plain
clips. So:

* **There is one kind of skeleton.** Every skinned model's clips are bone clips, played the same way.
* **Humanoid is a profile, not a type**: the 22-bone description (already in `Retarget.h`) moves from the model's `.meta`
  into **`.skel` v2**, written at import (detected by name, editable in the Studio). It turns on features that need to know
  what a bone is: retargeting presets, mirror pairs, body-region presets for masks, foot roll and the humanoid rig template.
  Quadrupeds, tentacles and props simply have no humanoid profile; they get chains (also in `.skel` v2) instead.
* **A rig (`.rig`) describes how a skeleton is animated**: controls, constraints, IK chains (section 4). It is a separate
  asset so that one rig serves every model with the same skeleton, and a model without one still works (the Studio offers
  "Create rig from template": humanoid, quadruped, chain, or empty).

### 2.3 Posing: constraint-aware IK on top of FK keys

* **Keys are always FK** (local bone rotations and positions), as today. IK is how the animator *poses*, not what the clip
  stores. Reasons: clips stay cheap to play and blend, every existing tool (layers, mirroring, retarget, reduction) keeps
  working, and a pose looks the same on the server-less client and in the editor.
* Optional **IK channels** per chain (an IK target with an IK/FK blend, keyed like any track) are stored in the clip for
  re-editing and baked to FK when compiling (`.anim` stays bone-only). That gives animators the IK/FK switch they know from
  Maya/Blender without changing the run time. Run-time IK (`AnimationIk`) stays for game-driven goals (feet on slopes, hands on
  weapons) and gains the rig's joint limits.
* **Solver**: per-chain analytic two-bone IK where it applies (limbs; exact, stable, supports poles), and a
  **constrained FABRIK** for longer chains and full-body pulls: after each forward/backward pass the joint is projected back
  into its limits (hinge plane + angle range, swing cone + twist range). Full-body mode = a hierarchical pass (limbs first,
  then the spine as a chain towards the pulled effector, with pins as fixed points), weighted by per-bone stiffness. This is
  the approach of FABRIK-based full-body solvers (and close to what Cascadeur's "auto posing" builds on), predictable enough to
  key by hand, and cheap enough to run on every drag event.
* **Constraint kinds** (configurable per bone in the rig):
  `hinge` (axis, min/max angle; elbows, knees, fingers), `ball` (swing cone half-angles, twist min/max; shoulders, hips,
  neck), `fixed` / `locked axes` (per axis lock of rotation or translation), `stiffness` (0..1, how much a bone takes part in a
  full-body pull), `aim` / `look-at` (eyes, head with weight), `parent` (a prop follows a hand from a frame on; space switching
  with keyed switch frames), `copy rotation` / `copy position` with weight (twist bones, hair roots).

### 2.4 Curves and interpolation

The curve model exists and stays (Hermite keys with tangents and weights). Additions:

* **Ease presets per key** in a toolbar and the key's context menu: linear, ease in, ease out, ease in-out, stepped,
  overshoot (back), settle (elastic damping), and "match previous / next". A preset writes tangents and weights; it is not a new
  key type, so the run time is unchanged.
* **Blocking mode**: the timeline shows every curve stepped (a view mode, keys unchanged) and a "convert to spline" action;
  the standard blocking → spline workflow.
* **Breakdown (tween) slider**: inserts a key at the cursor between the previous and next pose (0–100 %, also "overshoot"
  past 100 %), on the selected controls.
* **Rotation interpolation per track**: Euler (editable curves per axis, as today) or quaternion (slerp, no gimbal problems; the
  curve editor shows the angle to the previous key). Euler filter on demand.
* **Retime**: drag a range on the ruler to stretch it; "time warp" curve per clip (optional, compiled into sample times).

### 2.5 Import: converted to Studio clips by default

Kamil wants imported animation converted into the Studio's keys by default. Decision:

* A model's import settings gain **"Animation: Convert to Studio clips"**, **on by default in every project, existing ones
  included** (Kamil, 2026-12-20: existing projects adapt; the next import of each model converts its takes). Each take becomes `Assets/<model folder>/<Model>.anim/<Take>.clip` (a folder next to the model):
  a key per frame reduced with the existing `reduceKeys` (0.25° / 2 mm default), events and markers kept, foot contacts detected
  for humanoids. The `.clip` remembers its source: `"source": {"model": "<id>", "take": "Run", "hash": "<content hash>"}`.
* **Reimport**: a clip nobody edited (its content still matches the hash it was written with) is regenerated silently; an
  edited clip keeps the user's keys and the Studio shows "source changed" with **Update keeping my edits** (the user's changes are
  stored as a correction layer over the new source, using the stage-4 machinery) or **Replace**. So the default is editable keys,
  and nothing a user did is lost on reimport.
* Turning the setting off gives today's behaviour (clips played from the imported `.anim`, editable through "Edit (correction
  layer)"). Useful for huge mocap libraries where nobody will hand-edit.
* Retargeted clips (Retarget window, BVH) already land as `.clip` and get the same `source` record.

### 2.6 Chaining clips that depend on the previous pose (Kamil's open question)

Two options were on the table: (a) the next clip starts from the **last frame of the previous one**, or (b) the next clip has its
**own start pose** and the engine blends; (b) with a plain cross-fade does not fit every predecessor (an attack starting from a run
looks different than from idle, and a cross-fade averages two moving poses into mush).

**Recommendation: both, split between authoring and run time, with neither as a hard requirement:**

1. **Run time: inertialized transitions instead of cross-fades** (the technique from Gears of War / "Dead blending"). When clip B
   starts, the engine records the difference between the pose actually shown (and its velocity) and B's first frame, then
   decays that offset to zero over the transition time with a smooth curve that preserves velocity. Only B is evaluated (cheaper than
   a cross-fade), B's start pose is honoured exactly after the decay, and it fits **any** previous pose, including ones from blend trees,
   layers or IK. This becomes the default transition for `AnimationPlayer` and animator transitions (`"blend": "inertial"`; cross-fade
   stays available). Cost: one offset per bone per transition.
2. **Authoring: "follows" links with entry variants** for transitions that must match exactly (combo attacks, sit → stand):
   * A clip can declare `"follows": [{"clip": "<id>", "at": "end" | <time>}]`. In the Studio, the predecessor plays before the clip in the
     timeline (greyed lead-in), its last pose is a ghost, and **"Match start"** sets the clip's first key to the predecessor's pose at
     that moment (exact continuity, option (a)).
   * When one clip follows several predecessors, the clip keeps its own neutral start (option (b)) and each predecessor gets an
     **entry variant**: a short additive correction (first N frames, decaying to zero) that turns that predecessor's end pose into the
     clip's start. Stored in the clip, compiled as small additive tracks; the animator picks the variant whose predecessor just played,
     otherwise falls back to inertialization. The Studio makes a variant with one click ("Make entry from Run") and the animator can
     edit it like any layer.
   * Exit side: `"exitPose"` time markers say where a clip can hand over; the Studio's **Sequence** panel lays clips end to end
     (A → B → C) and previews the chain with the chosen transitions, so a combo is authored and checked as one.
3. **Pose matching at the transition (later stage)**: an animator transition can start B at the frame whose pose best matches the
   current pose (search over B's first second using a few key bones' positions and velocities). This is what motion matching does in
   general; here only for picking B's start time.

Why this split: inertialization solves the general case (unknown predecessor) with no authoring work; follows/entry variants give
artists exact control where it matters; both keep clips independent files that still play anywhere.

### 2.7 Clip regions ("which part of the body this animation is about")

* A clip gets a **region**: `"region": {"preset": "upperBody" | "fullBody" | "leftArm" | ..., "bones": [...], "exclude": [...]}`, the
  same shape as animator layer masks (presets need the humanoid profile; custom regions are bone lists, so they work for any skeleton).
* The Studio sets it automatically from the bones the animator actually keyed (with a "lock region" option) and shows it as a highlighted
  body area in the picker.
* At run time a layer with no explicit mask uses its clip's region; `Animation.Play` on a layer can overlay a regional clip without
  writing a mask. Bones outside the region are never written by the clip (today an untracked bone falls back to rest pose in some paths:
  regional clips use `sampleClipOver`).

---

## 3. Formats

### 3.1 `.skel` v2

v1 + an optional humanoid block (`HumanBone` → bone index) and named chains. Written by the importer (detection), editable in the
Studio's Skeleton panel. `.meta`'s `"humanoid"` / `"chains"` are read once and migrated.

### 3.2 `.rig` (JSON, `Assets/**`)

```json
{ "version": 1, "skeleton": "<model id>", "template": "humanoid",
  "joints": {
    "LeftLowerArm": {"type": "hinge", "axis": [1, 0, 0], "min": 0, "max": 150, "stiffness": 0.5},
    "LeftUpperArm": {"type": "ball", "swing": [80, 110], "twist": [-60, 60]},
    "Hips":        {"lockTranslation": [false, false, false]}
  },
  "chains": [
    {"name": "LeftArm", "start": "LeftUpperArm", "end": "LeftHand", "solver": "twoBone", "pole": "auto"},
    {"name": "Spine", "start": "Spine", "end": "Head", "solver": "fabrik"}
  ],
  "controls": [
    {"name": "LeftHandIK", "chain": "LeftArm", "shape": "cube", "color": "#3fa9f5", "space": "world"},
    {"name": "LeftFoot", "chain": "LeftLeg", "shape": "foot", "roll": {"heel": "LeftFoot", "ball": "LeftToes"}},
    {"name": "Head", "bone": "Head", "shape": "circle", "lookAt": true}
  ],
  "selectionSets": [{"name": "Fingers L", "bones": ["LeftThumb1", "..."]}],
  "picker": "humanoid" }
```

Joint angles in degrees in the bone's local frame relative to its rest pose. The run time reads `joints` (limits for `AnimationIk`);
controls, sets and the picker are editor data.

### 3.3 `.clip` additions (format version 2, version 1 still read)

* `"source"` (2.5), `"region"` (2.7), `"follows"` + `"entries"` (2.6), `"rig"` (the rig the clip was posed with).
* IK channels: `{"ik": "LeftArm", "property": "target" | "pole" | "blend", "space": "world" | "<bone>", "curves": [...]}`, baked into
  the chain's bone tracks at compile time (the bone tracks the bake overwrites are not stored).
* Per-key `"ease"` is not stored: presets write tangents. `"rotation": "quaternion"` tracks get `"interp": "slerp"`.

### 3.4 `.anim` v4

Adds the clip region (bone hashes) and entry variants (additive tracks per predecessor clip hash) to the metadata. Bone tracks unchanged.

---

## 4. The rig and posing in detail

* **Templates**: humanoid (from the humanoid profile: two-bone arms and legs with auto poles, foot roll, FABRIK spine, look-at head,
  default limits from human ranges of motion), quadruped (four two-bone/three-bone legs, spine, tail chain), chain (any bone chain),
  empty. A template fills the `.rig`; the animator tunes limits with live gizmos (cone and arc shapes drawn on the joint).
* **Manipulation in the viewport**:
  * click a control or bone; **drag** = move the effector (IK) or rotate (FK), depending on the tool and the chain's IK/FK blend;
  * **pins** (as today, now part of the rig session and saveable per clip as "planted" ranges: a foot pinned between frames 12 and 30
    stays there while the hips move);
  * **full-body pull** (Alt+drag): the spine and the other limbs follow with their stiffness;
  * **symmetry** toggle: edits on one side apply mirrored on the other (uses mirror pairs);
  * gizmo spaces: local, parent, world, gimbal (shows Euler axes as they are keyed).
* **Constraint feedback**: a joint at its limit turns orange; Shift while dragging ignores limits for the drag (for cartoony poses),
  the key is still written.
* **Picker panel**: a 2D body diagram (humanoid) or the rig's control list (other rigs); click = select, drag = box select,
  double-click = select chain. Selection sets as buttons.

---

## 5. Feature list ("feature complete" for in-engine animation)

Grouped by priority. **P1** is needed to call Animation Studio usable as the main tool; **P2** makes it competitive with DCC tools
for game animation; **P3** is later.

**P1, core**
* Workspace with viewport, picker/outliner, timeline (dopesheet + curves), inspector, pose library (section 6).
* `.skel` v2 humanoid profile, `.rig` with templates and constraint editing (hinge, ball, locks, stiffness).
* Constraint-aware IK posing (two-bone, constrained FABRIK), pins and planted ranges, full-body pull, symmetry.
* IK/FK channels per chain with blend, baked at compile.
* Ease presets, blocking (stepped) mode, breakdown slider, retime by dragging.
* Import converts to Studio clips by default, with source tracking and safe reimport.
* Inertialized transitions at run time (default), clip regions.
* Undo everywhere, auto-key, copy/paste of poses and keys across clips, mirror.
* Ghost (semi-transparent) skinned mesh in the renderer for onion skin and lead-in poses (the open issue from animation-editing.md).

**P2, workflow**
* Follows links, Match start, entry variants, Sequence panel for chains/combos.
* Editable motion trails (drag a point on the trail to move the key), arcs view.
* Foot roll / heel-ball-toe pivots, look-at control, parent (space-switch) constraint with keyed switches for props.
* Root motion editing: a root track derived from the hips, editable path in the viewport, "in place" toggle.
* Per-region summary rows in the dopesheet, selection sets, key filters (only selected controls / only rotation).
* Reference: an image or video plane in the viewport (rotoscoping), camera bookmarks.
* Retarget, pose library, clean-up tools as Studio panels (they exist; moved and restyled).
* MCP tools and the C# editor API extended: `animation_rig`, posing with constraints, entry variants (AI assistants can animate too).

**P3, later**
* Pose matching for transition start (2.6.3).
* Secondary motion helpers: spring/jiggle bake for tails, hair, antennae.
* Physics assists: centre of mass display, balance hint, ballistic arc for jumps (Cascadeur-style fulcrum points).
* Blend shapes / morph-target tracks for faces: done, see [blend shapes](blend-shapes.md).
* Export of clips to glTF (for people who still want to finish in a DCC tool).
* Clip compression (ACL-like) for shipping; already an open issue.

---

## 6. UI layout

The Studio opens as a **workspace** (its own dock layout, switched from the main toolbar: Scene | Animation Studio), not as one more
floating window. It previews in its own world (the `PosePreview` renderer), so the scene is never touched; a "Preview in scene" toggle
shows the clip on the selected entity as today.

```
+--------------------------------------------------------------------------------------------+
| [Clip: Attack_01 v]  [Model: Knight v] [Rig: Humanoid v]   Select Move Rotate Pin  | Sym IK/FK |  Auto-key ● |
+---------------+----------------------------------------------------------+-----------------+
| PICKER        |                                                          | INSPECTOR       |
|  (body map)   |                    VIEWPORT                              |  LeftLowerArm   |
|   o           |     character on a floor grid, controls drawn as         |  Rotation  x y z|
|  /|\  [sets]  |     shapes, joint limits as arcs, ghosts of prev/next    |  IK/FK  ----o-- |
|  / \          |     keys, motion trail of the selected control            |  Limits: hinge  |
|---------------|                                                          |   0° .. 150°    |
| OUTLINER      |    [camera: persp v]  [ghosts: 2]  [trail]  [grid]        |  Stiffness 0.5  |
|  Hips         |                                                          |-----------------|
|   Spine ...   |                                                          | POSE LIBRARY    |
|  Controls     |                                                          |  [thumbs grid]  |
+---------------+----------------------------------------------------------+-----------------+
| TIMELINE  [Dopesheet | Curves | Sequence]   ease: [lin][in][out][in-out][step][back]  tween ─o─ |
|  |0    |10    |20    |30 ...   ruler with loop range, events lane, markers                     |
|  Full body ◆----◆-------◆                                                                       |
|   L arm      ◆-----◆--◆                                                                         |
|   R arm   ◆------◆                                                                              |
|  ◀◀ ◀ ▶ ▶▶  0:00.40 / 1:20  30 fps  speed 1×  loop                                              |
+--------------------------------------------------------------------------------------------+
```

Design principles:
* **One selection** shared by picker, outliner, viewport, timeline and inspector.
* **Common actions on the surface** (keyboard first: W/E/R tools, S key, K key all, Alt+drag full body, X symmetry, Space play, , . frame
  step, [ ] previous/next key), rare actions in menus.
* **Clear visual language**: left side blue, right side red, centre yellow (controls and outliner rows); keyed values in the inspector
  tinted, keys on the current frame filled; joints at limit orange.
* Built with the editor's ImGui widgets and colours (`Colors.h`, `Widgets.h`, `Timeline.h`, `CurveEditor.h`), restyled where the
  timeline needs it; translations in `packages/me.animation.studio/locales/pl.json`.
* Empty states that teach: no model → "Drop a skinned model here"; no rig → "Create rig from template".

---

## 7. Stages

Each stage is a commit series on its own branch and a pull request (merged only after Kamil's go-ahead).

| Stage | Scope |
|---|---|
| 0 | This note. |
| 1 | `.skel` v2 (humanoid profile + chains, migration from `.meta`), `.rig` format + templates, joint limits in `IkSolvers` (constrained two-bone and FABRIK) and in run-time `AnimationIk`; tests. |
| 2 | Package `me.animation.studio`: workspace, viewport (own preview world), picker/outliner/inspector, the Animation window's timeline and posing moved in, constraint-aware posing, pins, symmetry; undo; MCP `animation_rig`. |
| 3 | Curves: ease presets, blocking mode, breakdown slider, retime drag, quaternion slerp tracks; IK/FK channels and bake. |
| 4 | Import conversion by default (source tracking, reimport with "update keeping edits"), clip regions, `.anim` v4. |
| 5 | Inertialized transitions (run time, `AnimationPlayer` + animator), follows links, Match start, entry variants, Sequence panel. |
| 6 | Ghost skinned mesh in `me.render.universal`, onion skin and lead-in with meshes, editable motion trails, foot roll, look-at, parent constraint, root motion editing. |
| 7 | Documentation (package page, tutorial "Animate a character in the Studio"), sample, C# editor API, P3 items as separate tasks. |

## 8. Open questions

* ~~Default for existing projects~~: decided (Kamil, 2026-12-20): conversion is on in existing projects too.
* Whether the old Animation window should remain as a compact "property clip" editor for doors/lamps (proposed: the Studio handles
  both; property tracks show as their own group).
* Full-body solver quality is the main technical risk; stage 1 includes a test set of poses (reach, crouch with planted feet, look-at)
  with expected joint ranges, and the solver can be swapped behind the same rig API.

## 9. Progress

* Stage 0: done: this note (approved by Kamil on 2026-12-20, with import conversion on in existing projects too).
* Stage 1: done: `HumanBones.h` (the humanoid bone list and `BoneChainDef`, split out of `Retarget.h`), `JointLimits.h`
  (hinge, ball with an elliptical swing cone and a twist range, locked rotation / translation axes, stiffness; swing-twist
  decomposition; `limitRotation`, `atLimit`), `.skel` v2 (the humanoid profile, chains and per-bone limits; v1 files still
  read), `humanoidOf` / `setHumanoid` (layer mask presets and retargeting use the stored profile first), `Rig.h` (`.rig`
  JSON, templates humanoid / chains / empty, `applyRig`, `applyModelSettings`), `.rig` as an `Animation` asset. The solvers
  keep to the limits (two-bone: a pole on the wrong side of a hinge flips the bend, then clamped CCD passes; FABRIK: a pass,
  the joints clamped, a clamped CCD pass, repeated; CCD: clamped per step), with `limits = false` to ignore them. Run-time
  `AnimationIk` and the Animation window's posing pick the limits up from the skeleton with no change of their own. The model
  import bakes the `.meta`'s humanoid (or the one found by name, kept only when complete), chains and the rig named by
  `"rig"` into the `.skel`; saving a humanoid or chains in the Retarget window patches the `.skel` too. Tests
  (`RigTests.cpp`, procedural skeletons): limit math, `.skel` v2 round trip and v1 reading, the humanoid template on T- and
  A-pose skeletons (an elbow with the pole in front: -79° free, +79° limited, the hand still on the target), the chains
  template keeping a curled tentacle within its cones, `.rig` round trip, model settings with a missing rig and missing bones.
  me.animation 0.6.0.
  Changes against the plan: the ball joint got an explicit `swingAxis` (the direction its first half-angle is measured
  towards) so the humanoid template can orient hip and shoulder cones anatomically; cones are symmetric per axis (as far
  forward as back), an asymmetric cone is a later refinement. The quadruped template moved to stage 2 (with the rig editor,
  where its legs can be checked visually). A rig edited after import applies at the model's next import until stage 2
  re-bakes on save.
* Stage 2: done: posing operations in `me.animation` (`RigPosing.h`: `chainForBone` picks the rig chain that ends at or
  passes through a bone, else the bone and its parents; `dragBone` with limits, full body (the body chain solved first,
  each bone weighted by its joint's stiffness, then the limb again), pins, symmetry and an automatic pole from the hinge
  axis for straight limbs; `rotateBone`, `applyPins`). `PosePreview` got a picking ray and an option to keep left drags for
  posing. The new editor package `me.animation.studio` 0.1.0: the Animation Studio window (toolbar, humanoid picker,
  outliner with search and selection sets, viewport with side-coloured bones, rig controls, pins, at-limit rings and a
  hinge arc / ball cone gizmo, inspector, timeline with key rows), posing in the viewport (Move / Rotate, Shift ignores
  limits, Ctrl full body, double click pins), keying (auto key or K, the first key of a bone also keys frame 0 with its
  previous pose), the rig editor (templates, live joint limits, assign to a model, rebuild; saving re-bakes every model that
  uses the rig, which closes stage 1's re-bake gap), one undo history for the clip and the rig, the MCP tool
  `animation_rig` (show, create, setLimit, assign), context menu entries and a Polish translation. Tests: posing on the
  procedural humanoid (a hand dragged within reach lands on the target with the elbow inside its hinge, out of reach the
  body closes part of the gap, lowering the hips with both feet pinned bends the knees forward within their hinges, symmetry mirrors the other arm).
  Changes against the plan: the old Animation, Pose Library and Preview windows are not moved in yet; they keep working
  on the same files and move in with stage 3, where the curve editor replaces their timeline. The quadruped template moves
  with them (it needs a way to tell front from hind legs that the chains template does not give yet). Only the container's
  g++ harness and syntax checks ran locally; the editor build is checked by CI.
* Stage 3: done: `CurveTools.h` in `me.animation` (ease presets as tangents, weights and interpolation: smooth, linear,
  ease in / out / in-out, stepped, overshoot, settle (two ordinary keys after the key), match previous / next;
  `setBlocking` / `steppedView`; `insertBreakdown` with rotations blended as rotations and overshoot past 100 %;
  `eulerFilter`; `setRotationMode`; `moveKeys`; quaternion tracks with `"interp": "slerp"`: Constant holds, Linear slerps,
  Cubic runs a squad through the neighbours, used by `compileClip` too). In the studio: key columns selected and dragged
  in time on the timeline, the ease menu (timeline and key context menu), the blocking view and To spline, the breakdown
  slider, a curve editor for the selected bone (keys and tangent handles, Alt breaks a tangent), the rotation mode and
  Euler filter in the inspector, and the pose library as a Poses tab (capture, apply with a weight, apply mirrored,
  mirror the whole pose). Character clips (bone tracks only, no base) open in the studio by default when the package is
  enabled. Tests (`CurveToolsTests.cpp`): every preset's shape, blocking and stepped view, breakdowns (45° halfway,
  past 90° at 120 %), moving keys, the Euler filter (170° -> -170° becomes 190°), Euler <-> quaternion round trips,
  squad smoothness (no step over 3° between 1/100 s samples), linear = slerp, `"interp"` in files and compiling.
  me.animation 0.6.1, me.animation.studio 0.2.0.
  Changes against the plan: the Animation window is not absorbed. It stays the editor of clips of scene objects and
  component fields and of correction layers, which the studio does not edit; the studio takes character clips. The
  Preview window stays too (previewing any clip on any model, including imported ones). IK / FK channels and their bake
  move to stage 6 with foot roll, look-at and the parent constraint, which need the same per-frame constraint
  evaluation. The time-warp curve per clip is left out for now: dragging key columns covers retiming in practice.
* Stage 4: done: `ClipConversion.h` (`convertsTakes`, `takeHash`, `clipContentHash` without `source` / `region`,
  `clipEdited`, `convertTake` with `reduceKeys`, `convertModelTakes`, `patchModelClip`). The model import writes the takes
  as imported to `<id>.source.anim`, converts them to `<Model> Animations/<Take>.clip` and writes the compiled clips as
  the model's `.anim`, so the model plays the Studio clips under the take names; compiling a converted clip patches the
  model's `.anim`. A new import regenerates unedited clips, keeps edited ones and marks them with `pendingTakeHash`
  when the take changed. Models imported before this (no `.source.anim`) import once more. The setting is "Convert
  animations to Studio clips" in the model inspector and `convertClips` in the MCP tool. `.clip` `"source"` and
  `"region"`; `.anim` v4 carries the region; `updateRegion` (the top-most keyed bones, a keyed root = the whole body);
  at run time an animator layer without a mask, and an action's clip over a machine without a preset, take the clip's
  region. The studio's Clip panel: the source, Replace / Keep mine / Revert to the import, and the region (Automatic,
  whole body, presets, selected bones). Tests (`ConversionTests.cpp`): conversion within 0.6°, hashes ignoring
  source and region, regeneration, edited clips kept and marked, another model's clip untouched, patching, regions
  from keys, `.anim` v4 round trip. me.animation 0.7.0 (dependents updated), me.modelimport.assimp 0.5.0,
  me.animation.studio 0.3.0.
  Changes against the plan: the folder is `<Model> Animations` (a folder named `<Model>.anim` would look like a
  compiled clip file). "Update keeping my edits" as an automatic correction layer is not done: it needs the take the
  clip was converted from, which is gone once the file changed; the studio offers Replace and Keep mine instead, and
  undo after Replace keeps the user's version. Foot contacts are not detected during conversion (the Animation
  window's tool still does it on demand). Regions are not matched to presets automatically.
* Stage 5: done: `Inertialization.h` in `me.animation`: `InertialCurve` (the quintic of Bollo's GDC 2018 talk: starts
  at the offset with the pose's velocity, ends at zero with zero velocity and acceleration; a velocity away from zero is
  dropped, a fast approach shortens the decay) and `Inertializer` (per bone a translation offset along its direction
  and a rotation offset about its axis, decayed over the transition and added to the new pose before IK). It is the
  default for `AnimationPlayer` (`kAnimationCrossFade` / `FlagCrossFade` opts out) and for animator transitions
  (`"blend": "crossfade"` opts out; the Animator window has a Blend combo, the MCP tool documents the key). The
  machine itself is unchanged: `MachineState` counts started fades (`transitions`) and says whether the fade is
  inertialized; at pose level the layer shows only the state it goes to and the pose pass starts the inertializer from
  the pose shown the frame before (and the one before that for velocity). Fields and events still fade by weight, so the
  server's timing is the same either way. Entry variants: `ClipEntry` (the clip before it by file and name hash, a
  duration and a per-bone delta at the clip's start), `.clip` `"entries"`, `.anim` v5, `makeEntry`, `findEntry` and
  `EntryCorrection` (the delta fading out with a smoothstep); used instead of the inertializer when the clip that just
  played matches, on an `AnimationPlayer` and in the base layer of an Animator. `.clip` `"follows"` (file, clip name, hand-over time or the end).
  In the studio: a Follows section in the inspector (add a clip it follows, hand-over time, Match start, Make / Update /
  Remove entry with its duration) and playback with a lead-in (the end of the clip before, then this clip with the
  entry or the default inertialized transition, as a game shows it). Tests (`InertializationTests.cpp`): the curve's
  ends, monotony, start velocity, dropped and shortened cases; the inertializer's first frame (the pose on screen),
  halfway, exact end, the offset riding on a moving target, velocity carried over, size mismatches; entries made,
  stored in `.clip` and `.anim`, picked by name then by file, applied and finished, bones a skeleton lacks; the state
  machine's `"blend"` round trip and transition counter. me.animation 0.8.0 (dependents updated), me.animation.studio
  0.4.0.
  Changes against the plan: an entry variant is one delta pose that fades out with a fixed smoothstep over its
  duration, not a keyed additive track: it covers the "first N frames decaying to zero" case, and its duration is
  editable, but its shape is not keyed yet. Entries apply only on the base layer of an Animator (a masked layer's
  correction would need the layer's mask at pose level) and not on zero-time transitions (the state before is gone by
  then). The lead-in is a playback mode with a label on the timeline rather than greyed frames drawn left of frame 0.
  The Sequence panel and `"exitPose"` markers are left for stage 7, where they fit with the tutorial and sample (a
  combo authored end to end); pose matching at the transition stays a later stage, as planned.
* Stage 6: done: a ghost material in `me.render.universal` (`ghost.slang`: unlit, transparent, the item's tint and
  opacity, brighter at the silhouette; `MaterialSystem::ghostMaterial()`), and ghost figures in `PosePreview`
  (`Figure::ghost`, skinned like any figure). In the studio: onion skin (ghosts at the keys before and after the cursor,
  or every N frames), an orange ghost of the clip it follows near its start and during the lead-in, and the selected
  bone's motion trail with its keys as dots (a click goes to the key and grabs the bone). `RigPosing.h`: `rollFoot`
  (heel up about the ball with the toes kept flat, toes up about the heel, the leg solved to the moved ankle),
  `lookAt` (bones top first, each taking its share of the turn, within limits), `aimAxis`, `lookAtBones`,
  `characterForward`. `ClipConstraints.h`: props with keyed parent switches that keep the prop in place
  (`setPropParent`, `propTransform`, `movePropAt`) and IK channels (`.clip` `"ik"`: a chain's end position and an
  FK/IK blend; `applyIkChannels`, `bakeIkChannels` into the chain's rotation keys, then `reduceKeys`). Studio:
  a Controls section (foot roll slider, look-at drags on look-at controls with Ctrl for IK, Animate in IK with a keyed
  blend), a Props section (add, parent at the cursor, offset, switches), and the quadruped rig template (legs found by
  shape, front / hind and left / right by position, hinges below the top of each leg, spine to the head with a
  look-at control, tail). Tests: foot roll both ways, look-at with and without limits, the quadruped template on a
  procedural dog (and refused on a biped), prop switches and offsets, `.clip` round trips, IK channels live and baked
  (the compiled clip holds the hand within 1 cm, FK outside the range, baking twice gives the same pose).
  me.animation 0.9.0 (dependents updated), me.animation.studio 0.5.0, me.render.universal 0.4.1.
  Changes against the plan: IK channels are baked when the studio saves, not when the clip compiles: compiling has no
  skeleton or rig, and the asset pipeline would have to find them for every clip; the result is the same compiled
  clip. A partial blend bakes on top of the keys the last bake wrote, so blends between 0 and 1 are for short
  hand-overs. The channel keys only the end's position (the pole stays automatic). Props are editor data for authoring
  holds and hand-overs; the run time does not attach objects (game code does, with `Animation.TryGetBone`). The trail
  is edited by grabbing the bone at a key, not by dragging the curve between keys. Root motion editing is left for
  stage 7 with the C# editor API, where tools for it fit (it needs the clip's root velocity edited as a curve).
* Stage 7: done: root motion (`RootMotion.h`: `motionBone` (the humanoid hips, else the shallowest bone with a position
  track), `measureRootMotion`, `makeInPlace` (the straight-line travel from the first frame to the last taken out of
  the motion bone's keys, sampled every frame and thinned with `reduceKeys`, and added to `rootVelocity`),
  `addRootMotion` (the exact opposite), `rootVelocityFromFeet` (the opposite of how fast the lowest foot moves while it
  is on the ground)); exit poses and sequences (`ClipSequence.h`: `"exitPose"` markers, `handOverTime` (a follows
  link's time, else the first exit pose, else the end: `"at": "end"` now means that), `buildSequence` (back through each
  clip's first follows link, forward through the first clip that follows the last, cycles stopped),
  `locateInSequence`). Studio: **Exit pose** on the timeline toolbar and flags on the ruler; the timeline's
  **Sequence** view (the chain laid end to end, played once with each clip's entry variant or the inertialized
  transition, scrubbing, double-click opens a clip, **+ Then clip...** adds a follows link to the last one); the Clip
  section's **Root motion** part (Make in place, Put motion back, From feet, the velocity typed, Show travel: the path
  on the floor and the character moved along it while playing). The MCP tool `animation_studio` (`pose`, `follow`,
  `exitPose`, `sequence`, `rootMotion`) and the C# editor API `MultiEngine.Editor.AnimationStudio` on top of it (with
  the rig operations of `animation_rig`). The **Combo Chain** sample (a rigged mannequin and three punches chained with
  follows, exit poses and entries, made with these functions) and the tutorial "Animate a character in the Studio".
  The empty window (no clip, no rig) now says it edits nothing (the editor's undo self-test), and the bone search and
  the time field are view state. Tests (`RootMotionTests.cpp`): a walk made in place keeps its sway and bobbing, loses
  its travel, and comes back within 3 mm; a clip where no bone moves; the speed from feet that slide back 1.2 m/s;
  exit poses added, removed, compiled and read back; sequences from any of their clips, hand-over times, locating a
  time, a clip alone, a loop and the step limit. me.animation 0.10.0 (dependents updated), me.animation.studio 0.6.0.
  Changes against the plan: the root path is shown and the root velocity edited as numbers, not dragged in the
  viewport, and root motion is the straight-line part only (a curved path, such as a turn, stays in the keys: the run
  time has one velocity per clip). The sequence is made from the follows links rather than stored as its own asset, so
  a combo is still a set of independent clips. The P3 items (pose matching at transitions, secondary motion, physics
  assists, morph targets, glTF export, clip compression) stay open as separate tasks. (Morph targets came later:
  [blend shapes](blend-shapes.md).)
