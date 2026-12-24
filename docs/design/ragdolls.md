# Ragdolls from a rig, and joints that hold a pose

A model with a skeleton becomes a ragdoll in one step, and the joints of a ragdoll have motors, so a character can stagger
from a hit and keep its feet (ROADMAP item 3). Packages `me.physics` (motors) and `me.animation` (the ragdoll).
Status: **implemented 2026-12-23**; the bodies are drawn in the Scene view since 2026-12-24.

## What was missing

Physics had the joints of a ragdoll ([physics joints](physics-joints.md)), but a game had to build one body and one joint per
bone by hand, copy the bones back from the bodies on every client, and could only let it fall: cone and
six-degrees-of-freedom joints had no motor.

## Approaches considered

1. **A baked ragdoll asset** (Unity's wizard, Unreal's physics asset). Full control, but a step per model, a new file format
   and an editor. The skeleton already has what the asset would hold: a box per bone (from the vertices it moves) and
   joint limits from the rig. An asset can still come later as an override.
2. **Ragdolls simulated by each client.** Free for the network, but every player sees another corpse, and the server cannot use
   it: a body that blocks a door or is hit again has to be the same for all.
3. **Bodies as ordinary server entities, made from the skeleton when needed (chosen).** Replication, interpolation, interest
   management, saved games, queries and joints to other things work as for any entity. The cost is 16 moving entities per
   fallen person, for as long as it is a ragdoll.

## Motors

- `Cone` and `SixDof` take the two motors that hinges and sliders have. *Velocity* turns (and moves) at a speed around the
  joint's frame. *Position* holds a pose: `motorRotation` is the turn from the start pose about the body's own axes, which is
  what a bone's animated rotation is, and `motorPosition` a place.
- A position motor is a spring to its target: `motorFrequency` (2 Hz as before for hinges and sliders) and `motorDamping`
  say how stiff, `motorStrength` / `motorTorque` limit its force. A weak one is pushed back.
- `reference` gives the zero pose instead of taking it from where the bodies stand. A ragdoll starts in the middle of a run,
  and its limits count from the model's rest pose.
- `RigidBody.minInertia` and `Joint.iterations` keep chains of strong motors calm (see below). `Collider.ignore` names an
  entity that a collider passes through: the character whose ragdoll it is.

## The ragdoll

`Ragdoll` is a component of the character (`active`, `strength`, `balance` and the settings, all with defaults that a game can
change). `RagdollSimulation` runs on the server at the end of the animation system's tick, before physics.

- **Bodies** (`ragdollBodies`). A humanoid gets 16: hips, spine, chest, head, and upper and lower limbs with hands and
  feet. Other skeletons, or `kRagdollAllBones`, get one for each bone whose vertices span at least `minSize` of the model. The
  shape is the capsule used for hit tests, the mass is shared out by volume.
- **Joints.** A hinge or a cone with the limits of the model's rig; without a rig a humanoid takes them from the humanoid
  template, any other bone from `swing` and `twist`.
- **Start.** The bodies stand where the animated bones are and move as they moved in the last tick. Pairs that touch in the
  rest pose or at the start do not collide with each other (a joint that leaves everything free takes the pair out).
- **Strength.** Each tick the motors get the pose the animation goes on playing. The default torque (a quarter of the weight at
  the end of the model's length) is about what a person needs to hold a leg out straight.
- **Balance.** A six-degrees-of-freedom joint to the world holds the root body where the animation has it. It stands in for
  the work of the feet: there is no balancing controller.
- **Clients** get the parts like any other entities and put the bones where they are, in place of IK and foot placement, with a
  0.1 s blend in and `fade` out. The server's bones on demand (hit capsules, `TryGetBone`) follow the bodies too.
- **After a fall** the entity follows its body (`kRagdollFollow`), so it gets up where it lies.
- **Saved games** keep the parts; a new simulation takes them over by owner and bone.

## The plan in the Scene view (2026-12-24)

- The editor draws what `ragdollBodies` and `placeRagdoll` return, the functions the server makes its bodies with, so the picture
  cannot differ from the game. `RagdollOverlay` (package me.animation) keeps a plan per entity until its model, rig or settings
  change.
- **Pose.** In play mode the animation's, before that the pose a clip preview shows, else the rest pose. The range of a
  joint counts from the rest pose, so a bent elbow lies inside its fan.
- **When.** The selected `Ragdoll` or `RagdollLimb` always, like the selected collider; all of them with Gizmos > Show ragdolls. A limb's
  bodies are drawn strong, the animated rest of the character faint. Once a ragdoll is active the plan disappears: its
  bodies are entities with colliders, which the physics package draws.
- The Inspector says how many bodies and joints there are and where the limits come from, or why there would be none.
- Not chosen: preview entities in the edited scene. They would have to be kept out of saving, undo and picking, for lines that
  the overlay draws just as well.

## What changed during implementation: shaking motors

The first version collapsed, and with more torque it shook itself apart. Two causes:

1. Jolt measures a motor's frequency on the inertia of the joint's two bodies. The spine's bodies are light, but they carry the
   chest, head and arms, so "8 Hz" was far too soft. Each motor is now stiffer by the square root of (what hangs on the
   joint) / (its two bodies), and damped to match.
2. A thin capsule has almost no inertia about its own line, and the solver's 10 iterations did not converge on 16 stiff
   joints in a chain. The error grew into an oscillation. More iterations alone needed about 100.

A walking character of 16 bodies, 60 physics steps per second, the furthest joint from the animated pose while it should stand
(`animation_tests`; the walking foot itself moves about 7 cm per tick):

| Minimum inertia (times across the capsule) | Iterations | Furthest joint |
|---|---|---|
| 1 | 10 | 0.36 m (shakes) |
| 1 | 20 | 0.10 m |
| 2 | 10 | 0.10 m |
| **2** | **20** | **0.10 m** |
| 3 | 20 | 0.10 m |

The defaults are 2 and 20: both `Ragdoll.inertia` and `Ragdoll.iterations` can be changed.

## Not done

Ragdolls of single limbs and balance by stepping came later: [ragdoll limbs and steps](ragdoll-limbs-and-steps.md). Open:

- Drawing the planned bodies in the scene view before play.
