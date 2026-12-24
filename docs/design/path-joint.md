# Joints on a path, and the rest of Jolt's joint options

Mine carts, lifts, cable cars and roller coasters: a body that stays on a curve, with a motor, on open and closed
curves. Together with it every joint gets the constraint options of Jolt that were still missing and are useful in games
(ROADMAP item 3).

## Decision

- **`JointKind::Path`** on the same `Joint` component (Jolt `PathConstraint`): `anchor` stays on the curve of the entity
  `spline`, `pathTurn` says how the body turns on the way. Motor targets, limits and `position` are meters along the curve.
- **A `Spline` component** in me.physics: 32 points with a roll each, closed or open, continued by `next` on another entity
  without a limit. It is edited in the scene view, read and made from C# (`Splines`), and can be used for anything that
  follows a line.
- **Every joint** gets `motorSpeed`, `disabled`, `priority`, `positionIterations` and the outputs `force` and `torque`.
- New fields are at the end of `Joint` (and of the C# struct), so old scenes load unchanged.

## The curve: why not the roads' one

Roads and rivers (`TerrainVolume`) already have a curve with points in the scene view. What is shared and what is not:

- **The handles are shared.** The code that draws, drags, inserts and removes points moved from the terrain editor to
  `ScenePoints` (me/editor/ScenePoints.h). Roads drag their points over the ground, splines over a horizontal plane (Shift:
  up and down).
- **The curve is not.** A road is a uniform Catmull-Rom curve. With unevenly spaced points a uniform one makes cusps and small
  loops: harmless under a strip of asphalt, but a cart stops dead in a cusp. `SplineCurve` is centripetal, which never makes
  them. A road also has at most 16 points, no roll and no closed form, and me.physics cannot depend on me.terrain.
- Jolt's own `PathConstraintPathHermite` was not used: its "fraction" is a segment number plus a part of it, so a motor's
  target and speed would mean something else on every segment. `JoltPath` (PathJoint.cpp) measures in meters.

`SplineCurve` stores samples at even distances with their directions, and is a cubic between them: a place is found
without a search, and a motor at 5 m/s covers 50.0 m in 10 s. On a circle of 10 m made of 12 points the curve is 62.78 m long
(the circle: 62.83).

**Up.** By default up is as close to the entity's Y as the curve allows: rails, roads and cables never lean by themselves.
`carryUp` carries it along without twisting, for loops; on a closed curve the twist that is left at the end is spread
over all of it. A loop that ends beside its start leaves an open curve leaning a little (27 degrees in the test); a point's `roll`
corrects that.

**The nearest place** is searched from where the body was, so on a curve that crosses itself it stays on its own track.
When it is more than a meter off (game code put it elsewhere), the whole curve is searched.

## How the joint behaves

- **Start.** The body starts at the nearest place and keeps the way it stands to the curve there. With `normal` given,
  `axis` goes along the curve and `normal` up instead. Jolt takes the poses at creation as the place on the path, so the body is
  put on its place while the constraint is made and back afterwards; the solver then pulls it there.
- **Curves that move.** The curve is in the space of the connected body, or in the world. A spline that is the connected
  body itself (rails on a ship) never makes the constraint again; one that moves by itself or changes its points does,
  at the nearest place.
- **Turning is done by the position solver.** Jolt has no velocity term for the curve's bends (its source says so). With the
  usual 2 position passes a cart at 20 m/s on a 10 m circle is 3.8 degrees behind and 11 mm off. Path joints therefore use 8 by default:

  | Position passes | off the curve at 20 m/s | behind its turn |
  |---|---|---|
  | 2 | 11.0 mm | 3.8° |
  | 4 | 4.5 mm | 1.5° |
  | 8 (default) | 1.3 mm | 0.5° |
  | 16 | 0.2 mm | 0.1° |

  `PathTurn.Pitch` is the weak spot: a light cabin that swings 37 degrees on a 2 m arm in a tight bend is up to 65 mm off with 8 passes
  (42 mm with 16).
- **Speed.** A cart that rolls down a hill keeps 99.5% of the speed of a fall without loss.

## Network

The joint runs on the server and is not replicated, like the others. A cart is a moving body to a client: at 10 m/s in a bend it
costs 400 bytes/s, the same as a body that game code moves the same way (399), and is shown at most 2.2 mm off the curve at 30 Hz. Sending
only the distance along the curve instead of a Transform would save most of that. It was left out: a body that derails,
swings or stands on a ship needs its Transform anyway, and game code that reads Transforms on clients would need a special case.

The curve is sent once, reliably (about 0.5 KB per component), so clients can draw rails along it; `Static` entities are
loaded from the scene and not sent. Clients do not predict rides, as they predict no other dynamic body.

## Options of Jolt's constraints

Added:

| Field | Why |
|---|---|
| `motorSpeed` | A lift or a gate goes to its target at a set speed. Jolt's position motor is a spring that rushes there. The target itself moves at that speed and waits while the motor is stuck, so a lift that was held does not shoot off afterwards |
| `disabled` | Clutches, magnets, a cart lifted off its track, without losing the start pose |
| `priority` | Which joint gives way least when joints disagree |
| `positionIterations` | Long bridges: 16 planks sag 0.87 m with 20 passes instead of 1.31 m |
| `force`, `torque` | A bridge that creaks before it breaks, a crane that weighs its load |

There before: friction, springs of limits, motor strength (its force and torque limits), frequency and damping, breaking by force and
torque, velocity iterations.

Left out, and why:

- **Springs on the limits of a path, a cone, a pulley and the turns of six degrees of freedom.** Jolt has none there. A soft
  stop at the end of a track is a buffer body with a `Distance` or `Slider` spring.
- **Springs given as stiffness (N/m) instead of a frequency.** The frequency mode works the same for any mass, which is what one
  wants when a crate is swapped for a heavier one, and it stays stable. Both at once would be a second way to say the same.
- **Different motor limits each way** (a motor that pushes but cannot pull). Rare; game code can switch the motor by the direction.
- **Limits of a hinge beyond half a turn.** Jolt measures the angle within -180 .. 180 degrees. A screw or a winch needs turns counted
  by game code.
- **The swing type of a cone** (cone or pyramid): six degrees of freedom already is the pyramid.
- **The Baumgarte factor and the penetration slop** belong to the whole simulation, not to a joint.

## In the editor

Entity → Spline; the *Curve points* tool of the palette (a click on a point picks it); the points with their rolls in the
inspector; for a Path joint the choice of the curve, a slider that moves the body along it and a button that turns it to look along
it. The scene view draws every curve while editing, the selected one with its direction and banking, and for a selected
joint its stretch between the limits and the motor's target. MCP tools: `spline_set` (`physics_set_spline` until the curve moved to the core, see [curves](curves.md)), and `physics_add_joint` with type `path`.

A continuation (`next`) is an ordinary entity in the hierarchy ("Spline points"). Duplicating only the first entity shares it, and deleting only the
first entity leaves it.

## Checked

`path_joint_tests`: the curve, coasting, laps at 5 and 20 m/s, a stretch across the start of a closed curve, a lift with
a load and an obstacle, every way to turn, curves that move, a cart whose collider changes on the way, derailing at 14 m/s where 6 m/s holds, the new options on other joints, and a
client. Editor: tried in a running editor in a container (dragging, adding and removing points, undo, 80 points saved and
loaded, play mode with the **Rides** sample). Not tried on Windows or macOS by hand.
