# Ragdolls of single limbs, and balance by stepping

The two items the first [ragdolls](ragdolls.md) left open (ROADMAP item 3): a hit arm hangs while the character runs on, and a
shoved character takes a step to keep its feet instead of being held up by an invisible hand. Packages `me.animation` (both)
and `me.physics` (`Collider.internal`). Status: **implemented 2026-12-23**; the editor side was syntax-checked in a container,
not yet tried by hand, and nothing was tried on a character from a game yet.

## Limbs

### Approaches considered

1. **A mask on `Ragdoll`** (a list of bones). Components are flat structs without arrays, and each limb needs its own strength.
2. **The whole ragdoll on strong motors, with one limp arm.** Works today, but the rest of the character is then simulated: it
   wobbles, costs 16 replicated bodies, and game code that moves the character fights the physics.
3. **A component per limb (chosen).** `RagdollLimb` names the character, the bone the limb begins with and its strength.
   `Animation.StartRagdollLimb` puts it on an entity of its own, so a character has any number of them; a prefab may have one
   on the character itself. The settings are those of the character's `Ragdoll`, which may be switched off.

### Design

- **Every body exists, only the limb's are simulated.** The others are kinematic and follow the animation each tick: the limb
  hangs on them and is stopped by them. They are `ServerOnly`, so a limp arm costs the network 3 entities and not 16.
- **`Collider.internal`.** The animated body must not push crates or stop bullets a second time (the character has its capsule
  for that). An internal collider collides only with colliders that `ignore` the same entity; no query or zone finds it.
- **Clients** take only the rotation of a limb's bones from the bodies (`RagdollPart.limb`); the skeleton says where they are.
  So a hand stays on its arm while the character is interpolated or predicted differently from the server's bodies. IK and
  foot placement go on for all other bones, and a limb that starts or stops blends like a whole ragdoll does.
- **Both together.** When the whole character becomes a ragdoll, the kinematic bodies are let go with the speed they had. The
  limb's bodies stay as they are and keep their own strength: a character that stands on its motors with a broken arm.
- A teleport of the character makes the limb's bodies again at the new place.

## Steps

### Approaches considered

1. **A controller for the joints' torques** (as in physically simulated walking). The feet would really carry the body, but it
   needs tuning per skeleton, fails in ways a game cannot predict, and has to run at more than 60 Hz.
2. **Step clips chosen by direction.** Needs art for each character, and the feet do not land where the push requires.
3. **A plan of the hips and feet that the motors follow (chosen).** `balance` still holds the hips, but where they go is now
   the motion of a body that only its feet hold. When the plan says it falls, `balance` lets go.

### Design

`StepBalance` is the plan: pure code without a world, tested on its own. The body is an inverted pendulum on the feet. What
counts is its **capture point**, the hips' place plus velocity / sqrt(g / height): where a foot has to stand to stop it.

- **Start.** The momentum of the bodies without the legs gives how much faster than the animation it moves. While the capture
  point is over a foot's length around the hips, nothing happens: the motors hold that.
- **A step.** The foot that leaves the least to catch goes to where the capture point will be when it lands, at most
  `stepLength` from under the hips and never through the other leg. A ray finds the ground there; at a wall the foot lands
  beside it, over an edge only as far as there is something to stand on. The place is corrected until late in the step.
- **Caught.** The body comes to rest over the nearer foot and the other foot joins it.
- **Fallen.** The capture point is out of reach, there is nothing to stand on, or the body is half a leg from the plan.
  `Ragdoll.state` becomes `Fallen`: balance counts as 0 and the motors keep `fallStrength` of their strength, so it falls like
  a person and not like a sack. Starting the ragdoll again, or setting the state back, stands it up.
- **The bodies.** The hips' joint follows the planned hips. The legs' motors get the pose that two-bone IK within the rig's
  limits gives for the planned feet. The real body feeds back: a change of speed above 0.5 m/s is a new push, and when
  something holds the body back the plan stops where the body is.
- **The entity goes along** with the steps, so the character stands where it caught itself. A character's capsule may not
  fit there (beside a wall); the hips then move to the new place over about half a second instead of being jerked.

With the defaults (0.3 s per step, 0.65 of a leg), a person of 75 kg catches about 1.4 m/s in any direction: 106 of 108 shoves of
0.5 to 1.4 m/s in the plan's test. Quicker or longer steps catch more; all of it can be changed on `Ragdoll`.

## What changed during implementation

- **Kinematic bodies drifted.** A kinematic body kept the speed of its last move when its `Transform` stopped changing, so a
  limp arm sank with a chest that slowly left the character. The physics world now stops such a body where its `Transform` is.
  This also concerns any platform that game code moves for a while and then leaves alone.
- **The first plan walked back.** It lifted the rear foot while the hips were still behind the front one, fell backwards and
  took two steps back. Now the hips first come over the foot that stays.

## Not done

- Steps need a humanoid with both legs; other skeletons are held by `balance` as before.
- The plan assumes 9.81 m/s² downwards and does not turn the character into the push.
- Hands do not reach for walls.
- Drawing the planned bodies in the scene view before play.
