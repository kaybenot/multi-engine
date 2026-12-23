# Physics joints, stage 2: ragdolls, gears, pulleys, several joints on one body

The first version of joints (`Joint` component, Jolt constraints: fixed, hinge, slider, point, distance) covered
doors, drawers, ropes and welds. This stage adds what ragdolls and simple machines need (ROADMAP item 3).

## Decision

- Four new `JointKind` values on the same component: `Cone` (Jolt `SwingTwistConstraint`), `SixDof`
  (`SixDOFConstraint`), `Gear` (`GearConstraint`) and `Pulley` (`PulleyConstraint`). New fields are appended at the
  end of `Joint` (and of the C# struct, in the same order), so old scenes load unchanged with the defaults.
- **Several joints on one body** through a new field `Joint.body`: an entity keeps one `Joint`, but the joint can
  move another entity's body. An extra joint lives on an entity of its own (typically an empty child) with
  `body` = the body. Anchor, axis and normal are then in that body's space; the holder's own Transform is not used.
- **A frame with a normal.** `Joint.normal` turns the joint's frame around its axis (zero: any perpendicular, as
  before). Cone and six degrees of freedom need it; the older types use it too when given.

## Approaches considered for several joints on one body

1. **An array of joints in one component.** Components are flat structs described field by field
   (`ComponentRegistry`), replicated and saved per field; there are no variable-length arrays. A fixed array
   (say 4 joints) would multiply every field and the inspector.
2. **A second component type (`Joint2`, ...).** Same limit, more names, no gain.
3. **Joints on other entities that point at the body (chosen).** No new mechanism: entity references already
   remap in prefabs (`ME_FIELD_ENTITY`), the hierarchy shows the joints as children, `JointBroken` names the holder.
   The cost is an extra entity per extra joint, which is cheap.

## Design

- **Cone.** `axis` is the twist axis (along the bone, away from the pivot), `normal` Jolt's plane axis.
  `coneAngle` limits the swing towards `normal`, `coneAngle2` across it (Jolt's plane and normal half cone angles:
  measured in `engine_tests`, the names are the other way round from what one would guess). Twist is limited by
  `limitMin` .. `limitMax` when `limits` = 1, otherwise free. `friction` maps to the swing-twist friction torque.
- **SixDof.** Frame X = `axis`, Y = `normal`. Per axis: locked (min = max, the default: a fresh six degrees of
  freedom joint is a weld), limited (min < max) or free (`freeAxes` bit). Rotation uses Jolt's pyramid swing type,
  so limits around Y and Z may be uneven and asymmetric. `spring` softens the translation limits, `friction` every
  axis. Limits change in place (`SetTranslationLimits` / `SetRotationLimits`), without making the constraint again.
- **Gear.** Jolt's gear needs the two hinges for drift correction (`SetConstraints`, raw pointers). The gear finds
  the first `Hinge` that moves or holds each body, takes its axis, and keeps references to both hinge constraints.
  Gears are synced after all other joints (a second pass), wait until both hinges exist, and are dropped together
  with a hinge they use (`dropConstraint` cascades), so a gear never reads a hinge whose bodies are gone. A gear
  needs a connected body. Jolt's convention is kept: the connected body (Jolt's body 1) turns `-ratio` times as far.
- **Pulley.** Made with this entity's body as Jolt's body 1, so the length is
  `|anchor - pulleyPoint| + ratio * |connectedAnchor - connectedPulleyPoint|` as the fields read. Without limits it
  is a rope: from 0 up to the length at the start (it can go slack, never stretch); `limits` set another range.
  `position` is the current length.
- **Breaking.** Cone: position impulse and the twist and swing impulses; SixDof: position and rotation impulses;
  Gear: its one impulse as torque; Pulley: its impulse as force.
- **Editor.** The inspector shows only the fields the type uses (cone angles, angular limits and twist in degrees:
  `FieldWidget::Kind::Degrees` now works on Vec3 fields too), a *Body* list, and the six free axes as checkboxes.
  The scene view draws the cone, the six degrees of freedom frame and a pulley's rope, and a selected body shows the
  joints that other entities put on it. `physics_add_joint` takes the new types and `body`, `normal`, `coneAngle`,
  `coneAngle2`, `ratio`, `pulleyPoint`, `connectedPulleyPoint`.

## Stages

1. Simulation, component fields, C# API, tests (`engine_tests`: cone limits each way, six degrees of freedom
   locked / limited / freed in place, gears with ratio and their hinges going away and back, pulley, a plank on two
   ropes, `body` in a prefab). Done.
2. Editor inspector, gizmos, MCP tool, documentation, the **Ragdoll and Machines** sample. Done (the editor was
   syntax-checked in a container, not yet tried by hand).
3. Motors on cone and six degrees of freedom joints (a target orientation and place, Jolt's swing-twist and per-axis
   motors), and a ragdoll made from a model's rig in one step: [ragdolls](ragdolls.md). Done.
4. Rack and pinion (`JointKind::RackAndPinion`, Jolt's `RackAndPinionConstraint`): a gear between a hinge and a slider, synced and
   dropped like a gear. `ratio` is the pinion's radius in meters. Either body may be the pinion, and each may be the body its
   joint moves or the one it hangs on; the axes are turned so that the slider's `position` is `ratio` times the hinge's.
   Done.

   The tests for it found a mistake in Jolt 5.6: a gear left its ratio out of the impulse on the second body. Wheels of any
   size exchanged the same torque, and with a negative ratio (a belt) they sped each other up without end.
   `cmake/DependenciesCore.cmake` corrects the header when it configures, and stops with a message if a new Jolt changed it.
