# Animation

Skeletal animation and animation of component fields: models with a skeleton (characters, monsters, tentacles, machinery) imported with their clips, your own clips made in the editor (the **Animation** window: keys of bones and of any field, such as a door's rotation or a lamp's intensity), fixes of animations from files and motion capture, retargeting between skeletons, state machines with layers. Clips are played by the [AnimationPlayer](api:AnimationPlayer) or [Animator](api:Animator) component. Every client poses the models itself and the GPU deforms the mesh. Only which clip plays goes over the network: a few bytes, and only when the clip changes.

| Where | What happens |
|---|---|
| import (editor) | FBX / glTF with bones or animated nodes → `.mesh` with weights, `.skel` (skeleton) and `.anim` (clips, sampled 30 times a second) |
| server | sets `AnimationPlayer` (which clip, speed, looping) and knows clip lengths ([Animation.ClipLength](api:Animation.ClipLength)), but never computes poses |
| client | plays the clip every frame, blends to a new one ([transitions](#transitions)), computes the bone matrices and the model's bounds |
| both sides | fields of components from clips (`Transform`, lights, the game's fields) are computed by the sides that have them: nothing goes over the network while they move |
| GPU | one compute pass deforms the mesh; every pass (camera, shadows, renderer features) draws the result like a static mesh |

## Example

A guard that walks and attacks once when told to (the clip names are in the model's Inspector → Animation):

```csharp
// Scripts/Server/GuardSystem.cs
using MultiEngine;

public sealed class GuardSystem : ServerSystem
{
    public override void OnStart()
    {
        foreach (var guard in World.Query<Guard>())
            Animation.Play(guard, "Walk");
    }

    public void Attack(EntityId guard)
    {
        Animation.Play(guard, "Attack", fade: 0.1f, loop: false);   // once, then hold the last frame
        // the server does not pose models, but it knows the clip's length: the hit lands at 40%
        float hitAt = Animation.ClipLength(World.Get<Model>(guard).Mesh, "Attack") * 0.4f;
    }
}
```

A client can read a bone of the pose it shows, e.g. to put a sword in a hand:

```csharp
if (Animation.TryGetBone(guard, "mixamorig:RightHand", out var position, out var rotation))
{
    ref var t = ref World.Get<Transform>(sword);   // a client-local entity
    t.Position = position;
}
```

The package's samples (Package Manager → Animation → Samples):

- **Waving Tentacles**: a glTF model with two clips, a server system that switches clips and a client system that attaches lights to the tentacles' tips.
- **Doors and Lights**: clips made in the Animation window that animate fields of components: doors on hinges with a lamp (a part of the door's tree), gameplay events at the end of the clips and a sign swung by a track only clients compute.
- **Retargeted Mocap**: a walk from a BVH file moved onto a character with another skeleton (a `.retarget` profile) and a controller with an upper-body wave layer and breathing.

Step by step: the tutorial [Your first animation](first-animation.md).

## Models and clips

- **Import.** Every model with bones or animation is imported with its skeleton. The model's Inspector → *Animation* shows the bone count and the clips with their lengths: these are the names for `AnimationPlayer.Clip` / `Animation.Play`. A clip with a name its exporter gave every take ("mixamo.com", "Take 001") is named after the file (e.g. `Strut Walking`). Parts without weights (a sword parented to a hand in the file) move with their node.
- **Takes become editable clips.** By default (*Convert animations to Studio clips* in the import settings, on in every project) each take of a model is converted to a `.clip` in a `<Model> Animations` folder next to the model: keys reduced within 0.25° / 2 mm, events and markers kept, and a `source` record of the take. The model then plays those clips under the take's names, so `Animation.Play(entity, "Run")` plays the `Run.clip` you can open and change in [Animation Studio](package:me.animation.studio). A new import of the model regenerates the clips nobody edited and keeps the edited ones (the studio shows when the take changed and offers *Replace* or *Keep mine*). Turn the setting off for large motion-capture libraries nobody will hand-edit: the takes then play as imported.
- **Clip regions.** A `.clip` records the part of the body it is about (`region`: a humanoid preset such as `upperBody`, or bones with everything below them, minus excluded bones). The studio sets it from the bones that have keys unless you lock it. An [animator layer](#animator-layers) without a mask of its own, and an action's clip laid over a state machine, move only the region's bones, so a waving clip plays on a layer without writing a mask.
- **Import settings** (the model's Inspector → Import, kept in its `.meta`): *Scale*; *Convert units to meters* (FBX from Mixamo and Maya is in centimeters: without it a character would be 170 m tall); *Rotate Y*: the engine's forward is -Z while Mixamo and glTF characters face +Z, so use **180**; *Root motion* (below).
- **Root motion.** Walk and run clips from Mixamo (without "In Place") move the hips forward. By default (*In place*) the import removes the horizontal movement of the root bone (the shallowest bone with animated position, e.g. the hips), keeps the vertical movement and stores the clip's average velocity. Game code moves the character, and [Animation.ClipVelocity](api:Animation.ClipVelocity) tells at which speed to play the clip so the feet do not slide: `speed = characterSpeed / ClipVelocity(...).Length()`. The Inspector shows it as *Root speed*. *Keep* leaves the movement as authored.
- **Clips from other files.** A clip's tracks find their bones by name, so a clip plays on every skeleton with the same bone names. Animations can live in files of their own (an FBX with only animation): set `AnimationPlayer.Clips` to that file.
- **No clip** (`Clip` empty, or no `AnimationPlayer`): the model shows the pose stored in the file (bind pose).

## Blend trees

A blend tree (`.blendtree`, Project → Create → Animation → Blend Tree) mixes clips by parameters:

- **1D**: clips at thresholds of one parameter, e.g. `Speed`: idle 0, walk 1.5, run 4. Between thresholds clips blend linearly.
- **2D**: clips at points of two parameters, X = right, Y = forward: idle (0, 0), walk (0, 1.5), run (0, 4), strafe left (−1.6, 0) and right. Weights come from gradient band interpolation (Johansen 2009), which works for points placed anywhere on the plane.

The file's Inspector lists the motions (model + clip, threshold or position, speed), previews the weights (a slider, or a point dragged over the 2D plot) and has two shortcuts: **Add all clips in this folder** and **Thresholds from root speed**, which sets thresholds and positions from how fast and where the clips moved their character before the import made them in place (the animation files need the same *Rotate Y* as the character). A tree's clips play in step (one normalized time), so the feet stay in rhythm while a walk turns into a run.

```csharp
public sealed class LocomotionSystem : ServerSystem
{
    public override void OnTick(float dt)
    {
        foreach (var e in World.Query<Hero>())
        {
            ref var hero = ref World.Get<Hero>(e);
            if (!World.Has<AnimationPlayer>(e)) Animation.Play(e, hero.Locomotion);   // a .blendtree AssetRef set in the Inspector
            // velocity along the character's axes: X right, Y forward
            Vector3 v = World.Get<CharacterController>(e).Velocity;
            float yaw = World.Get<Transform>(e).Yaw;
            var forward = new Vector3(-MathF.Sin(yaw), 0, -MathF.Cos(yaw));
            var right = new Vector3(MathF.Cos(yaw), 0, -MathF.Sin(yaw));
            Animation.SetFloat(e, "X", Vector3.Dot(v, right));
            Animation.SetFloat(e, "Y", Vector3.Dot(v, forward));
        }
    }
}
```

Parameters live in the [AnimationParameters](api:AnimationParameters) component (eight names per entity): names replicate reliably, values over the fast channel since they change all the time. The server does not pose models, so only clients blend.

## Animator (state machine)

An animator controller (`.animator`, Project → Create → Animation → Animator Controller) is a state machine of animations: states play a clip or a blend tree, and transitions move between them when conditions on parameters hold. Double-clicking it opens the **Animator** window (also Window → Animator):

- **States** play a model's clip or a blend tree (the *Motion* field; a file can be dropped from the Project panel), with a speed and looping. The orange state is the default one. Right-click the background (or Space): new state, paste; a state: *Make transition* (then click the target state), *Set as default state*, copy, duplicate, *Delete*.
- **Transitions** (arrows; drag from the dot on a state's right border to another state to make one; click one to select it, Alt+click or Delete removes it) have conditions on parameters (`Speed > 0.1`, `Grounded true`, `Jump trigger`), an optional *exit time* (normalized time of the state, e.g. 0.95 = nearly the end of the clip), a fade time and a *blend*: inertialized (the default) or cross-fade (see [transitions](#transitions)). **Any State** gives transitions from every state (a jump, a hit reaction).
- **Parameters**: `float`, `bool` and `trigger`. A trigger is a counter: [Animation.SetTrigger](api:Animation.SetTrigger) increments it and a transition uses one increment up. They all live in [AnimationParameters](api:AnimationParameters) (eight per entity), together with the parameters of the states' blend trees.
- **Events** of a state ("Hit" at 40 % of an attack): with *server* checked it is a gameplay event emitted in the server's world (damage, logic), unchecked a cosmetic one emitted in every client's world (footsteps, particles).

The graph works like the other graph windows (Shader Graph, Terrain Graph): the mouse wheel zooms, the middle or right button (or Alt+left) drags the view, dragging on the background selects several states (Ctrl / Shift adds), and the selected states move together. **F** frames the selection (or everything), **Delete** removes the selected states and transitions, Ctrl+C / V / D copies, pastes and duplicates states with the transitions between them, Ctrl+Z / Ctrl+Y undo, Ctrl+S saves. Each layer keeps its own view while the window is open; it is not saved in the file.

While playing, the window shows the selected entity's state (green, with a ring and a progress bar) and the state it is fading to (a fainter ring).

```csharp
// Scripts/Server/HeroAnimationSystem.cs
public sealed class HeroAnimationSystem : ServerSystem
{
    public override void OnStart()
    {
        foreach (var e in World.Query<Hero>())
            Animation.UseController(e, World.Get<Hero>(e).Animator);   // an AssetRef to the .animator, set in the Inspector
    }

    public override void OnTick(float dt)
    {
        foreach (var e in World.Query<Hero>())
            Animation.SetFloat(e, "Y", World.Get<CharacterController>(e).Velocity.Length());
    }

    public void Jump(EntityId hero) => Animation.SetTrigger(hero, "Jump");

    // events with "server" checked arrive here
    [Handler]
    void OnAnimation(in AnimationEvent e)
    {
        if (e.Name == "Hit" && Animation.IsInState(e.Entity, "Attack")) DealDamage(e.Entity);
    }
}
```

Over the network: the **server** runs the state machine (without poses: it only knows the lengths of clips and blend trees), so it decides when a state is entered and when gameplay events happen. Clients receive the [Animator](api:Animator) component: the state's name and an entry counter (a few bytes, only when they change). A client blends to that state and computes the pose and the cosmetic events itself. A client's local entities (e.g. a preview in a menu) run the machine locally. So does a client's **own predicted character** (the one its movement intent drives): its machine runs on this client without waiting for the server, so its states follow the predicted movement at once; set its parameters on the client too (a client system calling `Animation.SetFloat` for `ClientNet.OwnCharacter` every frame, from the predicted `CharacterController`) and its blend trees do not lag a round trip either. Its gameplay (server) events still happen only on the server; other players see the server's machine. `Animator` takes precedence over `AnimationPlayer` on the same entity.

The MCP tool `animation_controller` creates or changes a whole controller from JSON (states with a model and clip or a `.blendtree`, transitions, parameters, events).

## Transitions

When a new clip or state starts, its pose is blended in over the fade time. There are two ways, and the default changed in me.animation 0.8:

- **Inertialized** (the default): only the new clip plays. On the first frame the engine records how far each bone is from the pose that was on screen (and how fast it was moving), then that difference decays to zero over the fade time with a smooth curve that keeps the motion's speed at the start and ends at rest. The new clip's own pose is reached exactly when the fade ends, the result never averages two moving poses into mush, and it fits any pose before it: a blend tree, layers, a transition that was still running. It is also cheaper: one clip is sampled instead of two.
- **Cross-fade**: both clips play and their poses are mixed by weight for the fade time (how every transition worked before 0.8). Choose it per transition in the Animator window (*Blend*, or `"blend": "crossfade"` in the `.animator`), or with the [FlagCrossFade](api:AnimationPlayer.FlagCrossFade) flag of an `AnimationPlayer`.

Only poses change: fields animated by clips and events still fade by weight, and the server's machine (states, timing, gameplay events) is the same either way.

**Entry variants.** A clip made in the [Animation Studio](package:me.animation.studio) can carry an *entry* for a given clip before it: a correction from that clip's pose that fades out over a time you choose. When the clip starts right after that clip (on an `AnimationPlayer`, or in the base layer of an Animator when one state's clip hands over to another's), the entry is used instead of the inertialized transition, so a combo step or a sit → stand plays exactly as it was authored. After any other clip, the transition is inertialized as usual. Studio clips can also mark *exit poses* (markers named `exitPose`, compiled with the clip): the moments where the next clip of a combo may take over; put a gameplay event at the same time to start it from game code.

## Animator layers

A controller can have up to three **layers** over the base layer (tabs in the Animator window; **+** adds a layer with an "Empty" state). Each layer is a state machine of its own on the same parameters:

- **Blend *Override***: the layer's pose replaces the bones of its mask, by its weight. Bones of the mask the layer's clip does not move keep what the layers under it set, and a state that plays nothing (such as "Empty") changes nothing. Typically: attacking, aiming, waving with the upper body while the legs walk.
- **Blend *Additive***: the change of the layer's clips from their first frame is added to what plays under it (breathing, leaning, a flinch when hit). A clip saved as additive (the Animation window → clip settings → **Additive**, with a reference pose: its first frame or a model's clip at a time) already is a change.
- **Mask**: a preset part of a humanoid (upper / lower body, head, arms, left / right arm, legs; bones found by Mixamo, UE, Rigify, VRM names) and/or a list of bones (each with the bones below it), and bones left out. An empty mask is the whole skeleton.
- **Weight**: a number 0..1, optionally times a parameter (*Weight parameter*, e.g. `Aim` set with `Animation.SetFloat`), and from game code [Animation.SetLayerWeight](api:Animation.SetLayerWeight) (by index or name; a value below 0 goes back to the controller's weight).

```csharp
// server: an upper-body attack while walking
Animation.SetTrigger(hero, "Attack");                        // a transition in layer "UpperBody"
Animation.SetLayerWeight(hero, "UpperBody", wounded ? 0.5f : 1f);
if (Animation.IsInState(hero, "Attack", layer: 1)) { /* ... */ }
```

The server runs the machines of every layer: their gameplay events arrive on the server (only from layers that weigh more than 0), and the layers' states go to clients in the [AnimatorLayers](api:AnimatorLayers) component (a few bytes when a state or a weight changes). Clients blend the poses. An override layer costs a client about what a cross-fade does (≈ 1 µs per character with 60 bones), an additive one ≈ 2 µs.

### A clip over the Animator

An `AnimationPlayer` with the explicit-start flag (package me.actions writes it when an action starts) on an entity whose `Animator` plays is laid over the machine's pose (all layers): from `StartTick` / `StartTime` until `EndTick` (0: the clip's end), fading in and out by `Fade`. Clients play it on the time they show the entity at (their own predicted character: now), so a late start enters at the right phase.

## Your own clips: the Animation window

**Window → Animation → Animation** makes and edits `.clip` clips of the selected entity. A clip can animate the model's bones and **any field of a component**: a door's `Transform`, a light's intensity, a material's color, fields of the game's C# components (numbers, `bool`, vectors, rotations, enums, `AssetRef`).

- **New Clip** (the **+** in the toolbar) writes the file and gives the entity an `AnimationPlayer` that plays it. The list next to it switches between the entity's clips.
- **Record** (the red dot): a field changed in the Inspector or with a gizmo becomes a key at the time cursor; a field without a track gets one. The **+** at the tracks adds a track by hand (a field of the entity, of one of its parts, or a bone).
- **Dopesheet and curves** (**Tab**): box selection, moving, scaling in time (Alt + drag), copy / paste, interpolation (constant, linear, curve) and tangents (clamped, auto, free, broken), handles in the curve view (**Alt** turns only one side). **K** inserts keys with the values at the cursor.
- **Events and markers**: right-click the bar above the tracks. An event has a name, a number and a text; with *Gameplay (server)* ticked it arrives on the server, unticked (cosmetic) on clients. Game code: `[Handler] void OnAnimation(in AnimationEvent e)` (`e.Name`, `e.Value`, `e.Text`, `e.Clip`).
- **Preview in the scene**: the clip shows on the entity in the Scene view, but the scene does not change. Saving the scene, the scene's Ctrl+Z, a prefab made of the entity and play mode see the fields' own values. Scrubbing is not an undo step; edits of the clip are (Ctrl+Z in the window).
- **Clip settings** (the right panel, nothing selected): length, 30 / 60 frames, loop, *After end* (keep the last values or go back to the values from before the clip), the events' weight when clips are mixed, *Additive*.
- **In play mode** the window shows (read-only) what plays on the selected entity: the clip or the Animator's state, the time, blend tree and fade weights, on a client and on the server.

`Animation.Play(entity, clipAsset)` plays a `.clip` file with its settings (looping as the clip says); a `.clip` can also be the motion of an Animator state or of a blend tree.

### Parts of the tree and AnimationTarget

A clip made for an entity also animates its **parts**: entities attached to it (`Attachment`), such as a door's leaf and the lamp above it. While a clip is open, selecting one of its parts keeps the window on the clip, so the part's fields are recorded into it. A part's track does not name it by its name or entity id but by an [AnimationTarget](api:AnimationTarget) component with a random id, which the window adds to the part with its first track. So one clip plays on every copy of a prefab, and a duplicated part gets a new id. A track without a matching part (yellow in the list) waits to be assigned: right-click → *Assign target* or *Assign by name*.

### Blend shapes

A clip moves the [blend shapes](package:me.rendering) of a model by name: **+** → **Blend Shapes** lists the shapes of the selected entity's model, each is a track with values from 0 to 1. The entity needs no `BlendShapes` component. Clips made from a model's own takes have the file's shape animations already. Blending works as for other fields: a talking clip on a layer at half weight opens the mouth halfway, and what a clip does not name stays as the component says. Shapes are computed on clients; nothing is sent.

### Network: who computes a field

A clip plays on the server and on clients from the same tick (`AnimationPlayer` carries the start tick), so a player who joins in the middle sees the same phase. Who computes a field is chosen in the track's menu → **Computed on**:

| setting | who computes it | what goes over the network |
|---|---|---|
| **Auto** (default) | replicated fields: both sides; the others: clients | nothing while it moves (the field is "driven"); the final value once after the end |
| **Server** | the server only | the field's changes by ordinary replication (e.g. a field clients do not have) |
| **Clients only** | clients | nothing (a cosmetic effect) |
| **Both** | both | nothing while it moves |

A door opened by a clip costs one start message, not a stream of `Transform` (measured: 0 B/s instead of ≈ 800 B/s at 20 Hz). Gameplay events are emitted by the server only, cosmetic ones by clients only, each once per pass of the clip.

## Posing bones

A clip of an entity whose model has a skeleton shows the bones in the Scene view: clicking a joint selects the bone and switches to the **Pose bones** tool of the view's tool palette. Its gizmo (W move, E rotate, R scale) writes keys at the time cursor. While the tool is active, clicks beside the joints do not select other entities and Ctrl+Z / Ctrl+Y in the view go through the clip's changes, not the scene's; Esc lets go of the bone, and a second Esc (or Q) goes back to moving entities. The tool's options at the top right of the view have the gizmo, IK and pins; the **Pose** panel (the Animation window's right panel) has everything:

- **IK**: moving a bone with the move gizmo turns the bones above it (2: a limb bends at its middle joint; more: a chain of a spine or a tail).
- **Pin**: a bone stays where it is in the world while you move others (feet on the ground while crouching); its chain follows by itself.
- **Copy Pose / Bones**, **Paste**, **Paste Mirrored**, **Mirror Pose**, **Mirror Clip** (the whole bone motion from left to right; markers and events named `Left`/`Right`, `FootL`/`FootR` swap). Bone pairs come from the model's humanoid description or from their names.
- **Onion skin** (the skeleton a few frames before and after the cursor) and the selected bone's **Trajectory** (clicking the path sets the time).
- **Pose library** (Window → Animation → Pose Library, a `.poselib` file): poses with thumbnails, inserted into the clip with a weight or mirrored.

## Rigs and joint limits

A **rig** (`.rig`, Create from a template or by hand) says how a skeleton is animated: the **joint limits** of its bones, its IK chains, the controls you drag, selection sets and [hit capsules](#hit-capsules-on-bones) of its own. It belongs to Animation Studio, the character animation workspace being built (see the design note `docs/design/animation-studio.md`); the file and the limits work today.

- **Joint limits** per bone, relative to its rest pose: `hinge` (turns only about one axis, between a minimum and a maximum angle: elbows, knees, fingers), `ball` (a cone of swing with two half-angles and a twist range: shoulders, hips, the spine), locked rotation or position axes, and a stiffness.
- A model uses a rig through its `.meta`: `"rig": "<the .rig's asset id>"`. The model's import bakes the rig's limits into its skeleton, so **every IK solver keeps to them**: posing in the Animation window and run-time IK (`AnimationIk`) alike. An elbow no longer bends backwards when the pole is on the wrong side; the solver bends it the right way and turns the shoulder instead.
- Templates: **humanoid** (needs a complete humanoid: two-bone arms and legs with hinge elbows and knees, ball joints with human ranges elsewhere, a FABRIK spine, hand and foot IK handles, a look-at head), **quadruped** (four legs found by their shape: runs of bones that reach the ground, named front / hind and left / right; two-bone IK for three-bone legs, FABRIK for longer ones, hinges below the hip and shoulder, a spine chain to the head with a look-at control, and a tail chain), **chains** (every chain of the skeleton, or each unbranched run of 3+ bones, with ball joints) and **empty**.

```json
{ "version": 1, "skeleton": "<model id>", "template": "humanoid",
  "joints": {
    "LeftForeArm": {"type": "hinge", "axis": [0, -1, 0], "min": -5, "max": 150},
    "LeftArm": {"type": "ball", "axis": [1, 0, 0], "swing": [100, 95], "twist": [-90, 90]}
  },
  "chains": [{"name": "LeftArm", "start": "LeftArm", "end": "LeftHand", "solver": "twoBone", "pole": "auto"}],
  "controls": [{"name": "LeftHandIK", "chain": "LeftArm", "shape": "cube", "color": "#3fa9f5"}],
  "selectionSets": [{"name": "Left arm", "bones": ["LeftShoulder", "LeftArm", "LeftForeArm", "LeftHand"]}],
  "picker": "humanoid" }
```

Angles are degrees, axes are in the bone's own frame. **Humanoid** is not a kind of skeleton but a profile of one: the import finds the humanoid bones by name (or takes the description set in the Retarget window) and stores them with the skeleton, which turns on presets (layer masks, mirroring, retargeting, the humanoid rig). A skeleton without a profile works the same, without those presets.

## Run-time IK

Each client can bend the pose it shows with **inverse kinematics** while the game runs: a head that looks at the locked-on enemy, a hand on a ledge. (Feet on uneven ground have a component of their own: [foot placement](#foot-placement).) The `AnimationIk` component holds four goals, solved in order after the Animator's layers and an action's clip:

| Solver | What it does | Bones that turn (`chain`, 0 = default) |
|---|---|---|
| `TwoBone` | the end bone reaches the target, the middle joint (elbow, knee) bends towards the pole (no pole: the way the clip bends it) | its parent and grandparent (2) |
| `Chain` | FABRIK: the end bone reaches the target | the bones above it (3) |
| `Ccd` | CCD: the same, one joint at a time | the bones above it (3) |
| `Aim` | the end bone's `axis` points at the target, the turn spread over the chain | the end bone and the ones above it (1) |

Solvers keep to the skeleton's [joint limits](#rigs-and-joint-limits) when its model has a rig.

```csharp
// client, every frame: the head (and the neck, the upper spine) look at the enemy's head
Animation.SetIkGoal(hero, 0, "mixamorig:Head", IkSolver.Aim, enemyHead, weight: 0.8f, chain: 3, axis: new Vector3(0, 0, 1));
// the left hand on a ledge, the elbow out to the side
Animation.SetIkGoal(hero, 1, "mixamorig:LeftHand", IkSolver.TwoBone, ledgePoint, pole: elbowHint);
Animation.ClearIkGoal(hero, 1);   // fades out over AnimationIk.Fade (0.15 s)
```

Targets and poles are world positions; a goal's weight reaches what you set over `Fade` and fades out the same way when the goal is cleared. `AnimationIk` is not replicated: each client keeps its own (a prefab may carry one with goals switched off). It changes **only what a client shows**: the server poses bones only on demand for [hit capsules](#hit-capsules-on-bones), without IK, so hits and other gameplay do not see it. For an attack that should hit where it is aimed, use an action's **aim** (package me.actions, `"aim"` in the .action): the server turns the attack's swept volumes the same way every client turns the pose (`AnimationAim`, written by me.actions; game code leaves it alone).

## Foot placement

The `FootPlacement` component puts a character's feet on the ground it walks on (stairs, slopes, rocks) instead of on the flat floor its clips were made on. Each client casts a ray down under each foot (from `StepUp` above the character's ground to `StepDown` below it, against colliders of `Layers`), lowers the hips by what the lower foot needs, bends each leg with two-bone IK so the ankle keeps its height above the ground found under it, and tilts the feet to the slope (at most `MaxSlope` degrees; flag `Align`). The heights follow the ground smoothly (`Speed`), and a ray that finds nothing (a jump, a ledge too deep) lets the foot go back to the clip.

```csharp
World.Add(hero, new FootPlacement());            // humanoid feet, 45 cm steps
World.Get<FootPlacement>(hero).Weight = 0f;      // off in a cutscene (fades at Speed; a ragdoll switches it off by itself)
// legs that are not humanoid: name the ankle bones
World.Add(horse, new FootPlacement { LeftFoot = AnimationParameters.Hash("FrontLeftHoof"), RightFoot = AnimationParameters.Hash("FrontRightHoof") });
```

It needs two-bone legs (the skeleton's humanoid profile, or the ankle bones named in `LeftFoot` / `RightFoot`) and package me.physics (on clients, colliders are placed where the client shows them). It is solved after the Animator's layers, an action's clip and aim, and before `AnimationIk`, whose goals win where both move a leg. Like IK it is cosmetic: only clients show it, the server's hit capsules do not include it. The component replicates, so the server can switch it off.

## Hit capsules on bones

Every bone that moves vertices has a **hit capsule**, made from the bone's box (the vertices it moves, stored with the skeleton at import): along the box's longest side, as thick as its other two sides. No setup is needed; bones thinner than *Project Settings → Animation → Thinnest bone* (1.5 cm) get none. The model's [rig](#rigs-and-joint-limits) can replace them (below). They answer "which bone did it hit": a head shot, a hand.

The server does not pose bones every tick. It poses an entity's bones **on demand**, when game code asks, from what plays: the Animator's base layer and override layers with their masks, an action's clip over the machine, or the `AnimationPlayer`'s clip with its fade. Additive layers, `AnimationIk` and foot placement are cosmetic and left out. Pass a time and the bones are where they were then, and so is the entity: give it the time of a lag-compensated hit, and you test what the shooter saw, also when the clip, the animator state or the action has changed since.

The past is kept for entities whose history is recorded: the ones with a `HistoryShape` (which `History.Raycast` needs anyway) and members of high-fidelity groups. The server notes what plays on them every tick (which clips and states, their times, fades and blend tree parameters; about 130 bytes a tick for a character with two layers) for as long as their positions are kept. For any other entity the clips and states playing now are wound back; one that started after that time is taken at its start.

```csharp
// server: the coarse lag-compensated hit first (History.Raycast, the entity's HistoryShape), then its bones as the shooter saw them
if (History.Raycast(player, msg.ShotTime, msg.ViewTime, msg.Origin, msg.Direction, 80f, out var past, ignore: shooter) && !past.World
    && Animation.RaycastBones(past.Entity, msg.Origin, msg.Direction, 80f, out var bone, time: past.Time))
    Damage(past.Entity, bone.Name.EndsWith("Head") ? 100 : 25);

// a sword's tip touching a bone now; all capsules, e.g. to draw them
if (Animation.OverlapBones(target, tip, 0.05f, out var touched)) Hit(target, touched.Bone);
Span<HitCapsule> capsules = stackalloc HitCapsule[64];
int count = Animation.GetHitCapsules(target, capsules);
```

`RaycastBones` takes a `radius` for a thick shot. On a client the same calls test the pose the client shows (aim assist, cosmetic decals). `Animation.TryGetBone` works on the server too now, with the same on-demand pose. A game build ships the skeletons (`.skel`) to the server for this.

**Seeing them.** The Scene view draws the hit capsules of the selected character (toolbar → *Gizmos* → *Show hit capsules*; *Show all hit capsules* for every character). While the game runs they follow the pose of the client in the view; with the server in the view they are the ones the server tests a hit against at that moment.

**Changing them.** A capsule made from the vertices is not always what a game wants: long hair makes a head too big, a hand has a capsule per finger. The rig sets a bone's own capsules, in [Animation Studio](package:me.animation.studio) (the **Capsules** tool) or in the `.rig` file:

```json
"hitCapsules": [
  {"bone": "Head", "from": [0, 0.06, 0], "to": [0, 0.14, 0.01], "radius": 0.1},
  {"bone": "HairTail1", "none": true}
]
```

`from` and `to` are the ends of the capsule's middle line in the bone's own frame (without `to`: a ball). A bone may have several, or `"none": true`. Bones the rig does not list keep their automatic capsule, unless it says `"autoHitCapsules": false`. Saving the rig writes them into the models that use it. Cloth lies on the same capsules; ragdolls always make their bodies from the vertices.

## Ragdolls

A character with a skinned model becomes a ragdoll with one call. Nothing has to be set up: the server makes a physics body per bone that matters from the skeleton (a capsule around the vertices it moves), joins them with the limits of the model's [rig](#rigs-and-joint-limits) (a humanoid without a rig gets the usual ones), and starts them in the pose and with the speed the character has at that moment. Every client puts the model's bones where the bodies are. Needs package me.physics.

```csharp
// killed (server): falls the way the shot pushed it
Animation.StartRagdoll(enemy);
Animation.PushRagdoll(enemy, bone.Name, shotDirection * 60f);      // N·s

// hit but alive: motors hold the pose the animation goes on playing, so it staggers and keeps its feet
Animation.StartRagdoll(enemy, strength: 1f, balance: 1f);
Animation.PushRagdoll(enemy, bone.Name, shotDirection * 60f);

// a second later: an animated character again, blended over Ragdoll.Fade
Animation.StopRagdoll(enemy);
```

- **Strength and balance.** `Strength` is that of the motors in the joints: 0 is limp, 1 about a person's strength. `Balance` holds the hips where the animation has them; without it the character falls, holding its pose as well as it can. Both may change at any time: lower them together and a wounded character sinks to the ground.
- **The entity follows.** While `Balance` is 0, the entity's position follows its fallen body, so it is found, seen and gets up where it lies (`RagdollFlags.Follow`). After a fall, stop the ragdoll and play a get-up clip. Switch off your own movement of the character while it is down.
- **The bodies are entities** with a `Collider`, a `RigidBody`, a `Joint` and a [RagdollPart](api:RagdollPart) that names its owner: a hit on one is a hit on `Owner`. `Animation.GetRagdollPart(enemy, "mixamorig:LeftHand")` gives the one of a bone, to change it or to join something to it (dragging a body by its hand). They pass through their own character. Hit capsules and `TryGetBone` follow them.
- **Settings.** Add a [Ragdoll](api:Ragdoll) component to the prefab to change the defaults: mass, torque, stiffness, the limits of bones without a rig, the smallest bone that gets a body, the collision layer (one that does not collide with itself switches off collisions between limbs). `RagdollFlags.AllBones` gives a humanoid a body for every bone that is large enough. For strong motors keep `Inertia` and `Iterations`: they are what keeps them from shaking.
- **In the Scene view.** Select an entity with a `Ragdoll` (or a `RagdollLimb`): the capsules the server would make are drawn around the model in the pose it shows, with the range of every joint in yellow (a cone, or a fan for elbows and knees). Changes to `MinSize`, `Swing`, `Twist` and `AllBones`, and to the model's rig, show at once. Scene view → Gizmos → *Show ragdolls* draws them for every ragdoll in the scene, and for a selected skinned model without the component. An active ragdoll has real bodies: *Show all colliders* draws those.
- **Steps.** With `step: true` (`RagdollFlags.Step`) a humanoid that stands catches a push with its feet, and falls when it is too hard, when there is nothing to step on or when something is in the way. See below.
- **Cost.** A person is 16 moving bodies, simulated by the server and sent to the clients that see them. Stop the ragdoll, or remove the entity, when it has lain long enough.

### Catching a push with steps

```csharp
// shoved (server): takes a step or two, or falls
Animation.StartRagdoll(guard, strength: 1f, balance: 1f, step: true);
Animation.PushRagdoll(guard, "mixamorig:Spine2", shoveDirection * 90f);      // N·s

// every tick after that
var state = World.Get<Ragdoll>(guard).State;
if (state == RagdollState.Stepping) return;                                 // do not move the character now: its feet do
if (state == RagdollState.Held && now > shovedAt + 1f) Animation.StopRagdoll(guard);   // stands: animated again, where it is now
```

- The feet land where they stop the body, on the ground that is there (stairs, slopes, not over an edge). The entity goes along. What moves your character has to pause while `State` is `Stepping`.
- `Fallen` means the steps were not enough. Its balance then counts as 0 and its motors keep `FallStrength` of their strength (0 falls limp). `StartRagdoll`, or `State` = `Held`, stands it up again.
- `StepLength`, `StepTime` and `StepHeight` say how far, how fast and how high it steps. With the defaults a person catches a push of about 1.4 m/s; a shorter `StepTime` or a longer `StepLength` catches more.
- It needs a humanoid with both legs. Others are held by `Balance` alone.

### A single limb

```csharp
// shot in the arm (server): it hangs from the shoulder while the enemy runs on
Animation.StartRagdollLimb(enemy, "mixamorig:LeftArm");
Animation.PushRagdoll(enemy, bone.Name, shotDirection * 5f);

// healed; without a name: every limb
Animation.StopRagdollLimb(enemy, "mixamorig:LeftArm");
```

- The bone and all that hangs on it become bodies. The rest stays animated: your movement code, IK and foot placement go on. The limb hangs on the animated body and does not pass through it.
- `strength` holds the animated pose with motors, as for a whole ragdoll: 0.2 is a weak arm, 1 one that only gives way when pushed. Call it again to change it.
- A character has as many limbs as you start. When it becomes a ragdoll as a whole they keep their strength: `StartRagdoll(enemy, 1f, 1f)` with a limp arm stands with a broken arm.
- Mass, friction and the other settings come from a [Ragdoll](api:Ragdoll) component on the character (it can stay switched off), else the defaults. A prefab can have a [RagdollLimb](api:RagdollLimb) from the start: a tail, a loose sleeve.
- Only the limb's bodies are sent to the clients: 3 for an arm.

## Animations from files: correction layers and tools

A clip from an FBX or BVH file is not edited in place: importing the file again would overwrite it. The model's Inspector → *Animation* offers for every clip:

- **Edit (correction layer)**: a `.clip` file with a `base` (the model and the clip) that holds only your corrections: additive or overriding tracks, with a weight, a time range and blending. A new import of the file keeps the corrections and applies them to the new version.
- **Extract as clip**: a copy of the whole clip as a `.clip`, to edit freely.

Tools of the Animation window (the tools button; on the selected tracks or all of them, each one undo step): **key reduction** with a preview of what it saves and the largest error, **smoothing** (motion-capture noise), **loop repair**, **trimming** and **retiming** a range, **foot contacts** (markers `FootL` / `FootR` and a step event), **save baked** (a correction layer and its base as a plain clip).

## Retargeting

**Window → Animation → Retarget** moves clips of one skeleton onto another and writes them as `.clip` files (the game plays ordinary clips; there is no retargeting while the game runs):

- **Names**: the same bones after normalizing their names (prefixes like `mixamorig:`, `DEF-`, sides `Left` / `_l` / `.L`).
- **Humanoid**: the 22 bones of a person found by name (Mixamo, UE Mannequin, Rigify, VRM, CMU BVH), rest poses aligned (a T-pose and an A-pose give the same motion), the hips' motion scaled by the legs' length, optional foot IK.
- **Chains**: any creature: chains of bones of the source and the target (a different bone count spreads the turn along the chain), relative / copied rotation, translation, IK of the chain's end.

The window shows the source and the target side by side, playing the same clip. The settings can be saved as a `.retarget` profile, and a model's humanoid description and chains go into its `.meta`. **BVH** files (motion capture) import like models with one clip (units to meters, *Rest frame* in the import settings).

## Previews

- **Window → Animation → Animation Preview**: a model with a clip, a blend tree or a state on a floor, with scrubbing, speed, bones, footprints and two motions compared side by side.
- The **Inspector** of a file with clips, a `.clip`, a `.blendtree` and a model shows a small preview (with sliders for a tree's parameters).
- Previews render only while they are visible (a hidden window costs nothing): ≈ 0.03–0.05 ms of CPU per render.

## Editor API (C#) and AI tools

Editor code in C# (windows, menus, `[EditorTool]`) has [AnimationClips](api:Editor.AnimationClips) (create a clip, keys of bones and fields, events, reading, key reduction) and [Retargeting](api:Editor.Retargeting) (retargeting models, finding a humanoid):

```csharp
AnimationClips.Create("Assets/Animations/Spin.clip", length: 2f);
AnimationClips.SetFieldKeys("Assets/Animations/Spin.clip", fan, "MultiEngine.Transform", "rotation",
    new[] { new ClipKey(0, 0), new ClipKey(2, 360) }, axis: 1);
var files = Retargeting.Retarget(EditorAssets.Find("Assets/Mocap/walk.bvh"), EditorAssets.Find("Assets/Hero.fbx"));
```

AI assistants (MCP) have `animation_clip` (clips, tracks, events, tools), `animation_pose` (poses, IK, mirroring, the pose library), `animation_controller` (a controller with layers), `animation_blendtree`, `animation_retarget` and `animation_preview`.

### A 3D preview in your own window

[AnimationPreview](api:Editor.AnimationPreview) puts the picture of the Animation Preview window into an editor window written in C#: models posed by a clip at a time, other models hung on their bones (a weapon in a hand, as an `Attachment` with a bone places it in the game), and lines and capsules drawn over it (hit volumes, paths). The mouse orbits and zooms; it renders only in the frames the window draws it.

```csharp
AnimationPreview? _preview;

protected override void OnGui()
{
    if (_preview is null)
    {
        _preview = new AnimationPreview();
        int hero = _preview.AddFigure(heroModel);
        _preview.Attach(swordModel, hero, "RightHand", new Vector3(-0.12f, 0.08f, 0.02f), Quaternion.Identity);
        _preview.Frame(new Vector3(0, 1, 0), 1.5f);
    }
    Gui.Slider("Time", ref _time, 0, length);
    _preview.SetMotion(0, clips, "slash", _time);                       // pose it for this frame
    _preview.Capsule(bladeGrip, bladeTip, 0.08f, new Vector4(1, 0.4f, 0.3f, 1));   // this frame's overlays
    _preview.Draw(Gui.AvailableWidth, 360);
}

protected override void OnClose() => _preview?.Dispose();
```

| | |
|---|---|
| `AddFigure(model)`, `SetMotion(figure, motion, clip, time)`, `SetOffset` | models and their pose: a clip of a model file, a `.clip` or a `.blendtree` |
| `Attach(model, figure, bone, position, rotation)` | a model on a bone (or on its own with figure -1) |
| `TryGetBone(figure, bone, out position, out rotation)` | where a bone is in the current pose |
| `Line`, `Capsule` | overlays, added again every frame |
| `Frame(center, radius)`, `FrameAll()`, `Ground`, `Grid` | the camera (at a place, or at everything it holds) and the floor |
| `SaveImage(path, size, transparent)` | the picture as a PNG (an item's icon: no floor, no grid, a frame or two drawn first; `transparent`: alpha 0 where nothing was drawn, from the depth) |

## Shader Graph

The mesh is deformed before the shader runs, so graphs get the skinned positions and normals and work unchanged, Vertex offsets included. Two nodes give the mesh *before* skinning: **Bind Pose Position** and **Bind Pose Normal**, for procedural or triplanar textures that should stick to the skin instead of sliding while the model moves.

## Performance

- On the client a character costs a few microseconds: two keys and one interpolation per bone, then the matrices. The model's bounds come from per-bone boxes, not from vertices.
- Skinning is one dispatch per model and frame for all its characters, however many passes draw them (shadow cascades, the atlas, features). Where the GPU culls (Auto: from 64 animated objects, not on WebGPU), characters whose materials share a shader are one draw call; elsewhere each part of a character is one.
- An animated character always redraws the shadow tile of a local light it stands in.
- Field clips: ≈ 0.09 µs per entity with four animated fields on a client (10,000 entities: 0.9 ms a frame), about the same on the server per tick. Animator layers: override ≈ 1 µs, additive ≈ 2 µs per character with 60 bones.
- **Pose update LOD** (*Project Settings → Animation*): a skinned model farther than 25 / 50 / 100 m from the nearest camera gets new bones every 2nd / 4th / 8th frame (spread over the frames, so a crowd is not posed all at once). Its clips still run every frame and events still fire; a transition that starts poses it at once. 0 switches a step off. A model outside every camera's view gets new bones 4 times less often still (*Outside the view*; 1 switches it off) and is posed at once in the frame it comes into view; one within 4 m of the picture's edge counts as seen, because its shadow may fall into it. `Animation.TryGetBone` and attachments on a client follow the pose shown, so outside the view they move in the same steps.
- **Clip compression**: bone keys are stored in the `.anim` (version 6) as 48-bit rotations ("smallest three"), translations and scales as 16 bits an axis within the channel's range, and only the frames that linear interpolation between the kept ones does not reproduce within 0.03° and 0.2 mm. A clip that moves every bone all the time keeps about 40% of its bytes on disk and in game packages (mostly from the smaller keys); still channels and holds keep almost nothing. What plays keeps the keys compressed in memory too and reads them in place (a 10 s clip of 60 bones moving all the time: 112 KB instead of 287 KB, loaded in 0.1 ms instead of 1.1 ms; a pose costs 0.2 µs more in a crowd of many clips, 1 µs more for one clip over and over). The editor's tools get one key per frame. The imported takes kept for Animation Studio (`.source.anim`) stay exact.
- **Hit capsules**: a ray against a character's capsules on the server costs a pose (what a client spends on it: a few µs for 60 bones) and ≈ 0.02 µs per capsule, only when asked.

## In C++

- `me/animation/AnimationComponents.h`: `AnimationPlayer`, `AnimationParameters`, `Animator`, `AnimatorLayers`, `AnimationTarget`, `AnimationEvent`, `AnimationIk`, `FootPlacement` (the same layouts as in C#).
- `me/animation/ClipConversion.h`: takes converted to Studio clips, edit detection, patching a model's compiled clips. `me/animation/CurveTools.h`: ease presets, blocking, breakdowns, rotation modes, regions.
- `me/animation/ClipSource.h`, `me/animation/ClipTools.h`: the `.clip` source (curves, tracks, events), compiling to `.anim` v4, correction layers, additive clips, reduction / smoothing / loops / trimming / retiming / foot contacts.
- `me/animation/PropertyAnimation.h`: tracks of component fields (addresses, mixing, who computes a field).
- `me/animation/Retarget.h`, `me/animation/Bvh.h`, `me/animation/IkSolvers.h`, `me/animation/PoseTools.h`: retargeting, BVH, IK (two-bone, FABRIK, CCD), mirroring and pose libraries.
- `me/animation/AnimatorController.h`, `me/animation/StateMachine.h`: the `.animator` format (with layers and masks) and the state machine without poses (`stepMachine`, `enterState`); `AnimatorServerSystem` in `AnimationSystem.h` runs the machines of every layer on the server.
- `me/animation/AnimationSystem.h`: the client system (a `me::HostSystem` from package me.netcode), `AnimationSystem::forWorld(world)->boneMatrix(entity, "bone", m)`; `AnimationAssets` (loaded skeletons and clips).
- `me/animation/Skeleton.h`, `me/animation/AnimationClip.h`: the `.skel` / `.anim` formats (`ClipCompression`), `sampleClip`, `localToModel`, `posedBounds`.
- `me/animation/HitCapsules.h`: capsules from a skeleton, placed by a pose, ray and sphere tests; `AnimationServerSystem::bonePose` / `hitCapsules` / `raycastBones` pose on demand (at a network time). `me/animation/FootPlacement.h`: the foot placement solver; `me/animation/AnimationSettings.h`: Project Settings → Animation.
- The renderer does not depend on this package: it asks `me::skinPoseSource()` (`me/rendering/SkinnedPose.h`) for an entity's bone palette, so another package (a ragdoll, say) can provide poses the same way.
