# Hit capsules in the rig, and hit capsules in the editor

Design note for the follow-up of [animation, stage 3](animation-stage3.md) (section 2 and 7): the capsules that
`Animation.RaycastBones` and `OverlapBones` test can be set in a model's rig, and the editor draws them.
Packages `me.animation` 0.12.1 and `me.animation.studio` 0.6.1. Status: **implemented 2026-12-24**.

## 1. Starting state

Every bone that moves vertices had one capsule made from the box of those vertices. That needs no setup and is right
for limbs, but the box is only as good as the skin weights: a head with long hair gets a capsule as wide as the hair, a
hand has twenty thin ones, a cape bone can be hit, and nobody could see any of it: the editor drew nothing.

## 2. In the rig

**Decision.** The rig *overrides* the automatic capsules, bone by bone. A bone the rig does not mention keeps its
automatic one, so a model still works without any setup and a rig only lists what differs.

```json
"hitCapsules": [
  {"bone": "Head", "from": [0, 0.06, 0], "to": [0, 0.14, 0.01], "radius": 0.1},
  {"bone": "LeftHandIndex1", "none": true}
],
"autoHitCapsules": false
```

- `from` / `to` are the ends of the capsule's middle line and `radius` its thickness, in the bone's own space (as the
  axes of joint limits). Without `to` it is a ball. A bone may have several entries.
- `"none": true`: the bone has no capsule.
- `"autoHitCapsules": false`: bones without an entry have none (the default, true, is not written).
- An entry is kept however thin it is; *Project Settings → Animation → Thinnest bone* is only about automatic ones.

Approaches considered:

| Approach | Why not (or why) |
|---|---|
| A component on the entity | Every prefab of a character would repeat it, and it would be replicated or loaded for a thing that belongs to the model. |
| A list that replaces all capsules at once | A rig would have to repeat 20 good capsules to correct one, and a bone added to the model later would be missed. |
| **Overrides per bone, baked into the skeleton** (chosen) | Small rigs, and the game reads one thing: `Skeleton::capsules`. |

**Baking.** As with joint limits, a running game never reads the `.rig`. The model's import, and saving the rig, write
the capsules into the skeleton: `.skel` version 3 (`Skeleton::capsules`, `Skeleton::autoCapsules`). Servers already get
the `.skel` files. `hitCapsules(skeleton, minRadius)` merges both kinds, so the server's `raycastBones`, the client's
`hitCapsules`, the C# API and the cloth of `me.softbody` all follow the rig without changes.

Version 3 also stores `JointLimit::swingAxis`, which version 2 lost: a ball joint whose cone is not round (a hip, 100° to
the front and 50° to the side) had its cone turned to a default direction in the game, while the editor showed the right
one. Models with an older `.skel` are imported again when the project opens.

**Ragdolls keep the automatic capsules** (`boxCapsules`). Their bodies need one shape per bone along one of the bone's
axes, and a rig that merges a hand's fingers into one hit capsule should not take the fingers' bodies away.

## 3. Editing in Animation Studio

A tool, **Capsules** (R), next to Select, Move and Rotate. It draws every capsule over the posed model: automatic ones
green, the rig's own pink, the selected one white with four handles: its two ends, its middle (moves it) and its side
(the radius). Dragging an automatic capsule makes it the rig's own. Delete removes the selected one; the last one of a
bone leaves the bone without. The Hit capsules section of the inspector has the same as numbers, in meters (the bone's
space may be scaled), and:

- **Merge the bones below**: one capsule around the boxes of the bone and everything below it at rest
  (`coverCapsule`); the bones below get none. For hands and feet.
- **Copy to the other side**, and with Symmetry on every change: mirrored across the model's x = 0 plane at rest
  (`mirrorCapsule`), because the two sides' bones rarely have mirrored axes.

It is part of the rig's document: one undo history, Ctrl+S bakes it into every model that uses the rig. The
`animation_rig` tool has `hitCapsules` (what is tested now, with where each comes from) and `setHitCapsules`;
`MultiEngine.Editor.AnimationStudio` has the same for C#.

## 4. In the Scene view

`HitCapsuleOverlay` (editor part of `me.animation`) draws the selected entity's hit capsules, as the physics editor
draws its colliders. Gizmos → *Show hit capsules* switches it off, *Show all hit capsules* draws every character's. What
is drawn is what is tested:

- while editing: the pose shown (the Animation window's preview, else the model at rest);
- playing, a client in the view: the capsules of the pose that client shows;
- playing, the server in the view: the server poses the bones as for a hit now. It is the one place where the pose the
  server tests can be seen next to the entity.

## 5. Open

- Drawing the capsules of a past moment (what a lag-compensated shot was tested against).
- Damage zones on capsules (a name or a multiplier); today game code decides by the bone's name.
