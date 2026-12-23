# Fast bodies, surfaces and collision events

The first of five parts that bring the rest of Jolt Physics into the engine (the others: compound shapes, path joints, vehicles,
soft bodies). It covers what a body does by itself and what it feels when it touches something. Package `me.physics`.
Status: **implemented 2026-12-23** (`packages/me.physics/tests/PhysicsTests.cpp`).

## What was missing

`RigidBody` had mass, damping, friction, restitution and gravity scale; the server could only give an impulse at the center of
mass. A bullet flew through walls, a conveyor belt needed game code that moved every crate, nothing said that a vase hit the
floor, and queries stopped at the first hit. Two defects came up while comparing the engine with Jolt's settings: editing
the mass, friction or damping of a body during play did nothing, and a pile of a few thousand bodies could exhaust the
fixed 16 MB step buffer.

## Decisions

- **Fields on `RigidBody`, not a second component.** They are plain numbers with defaults that change nothing, so old scenes
  stay as they are, and the Inspector shows most of them for dynamic bodies only.
- **Surfaces are a component of their own** (`PhysicsSurface`). Belts and ledges are mostly static colliders, which have no
  `RigidBody`, and only few entities need one.
- **Nothing about bodies is replicated.** Clients do not simulate them, so the new fields cost no bandwidth. The exception is
  what the player's own character feels: `velocity`, `spin` and `oneWay` of a surface are sent (reliably, when they change).
- **Collision events are asked for per body** (`reportContacts`). Reporting every contact of every body would flood the
  EventBus with crates touching the floor. They are raised on the server only: a client sees interpolated bodies, and its
  contacts would not match. A game that wants a sound sends its own event.
- **Pushes are queued** and applied when the next step begins. An entity that was spawned and pushed in the same tick has no
  body yet; before, the push was lost. A force acts for the whole tick, whatever the simulation rate is.
- **Changing a setting never makes the body again.** Its joints, contacts and speed stay.

## Continuous collision detection

Jolt's linear cast: a body that moves more than a part of its own size in a step is swept, so it costs nothing while slow.
Only dynamic bodies are swept; a kinematic body goes where game code puts it. The sweep does not count turning, so a long
thin propeller blade can still pass through something small.

## One-way platforms

Jolt has no such thing, but asks before it accepts a contact. A contact is solid when the bodies already touched in the last
step (what lies there stays, however hard it is pressed), or when it comes from the open side: the way out points within 60°
of the direction, and the body was not inside a step ago. The last is the penetration less what the body moved in this step,
with 5 cm of slack. Characters are asked the same way, on the server and in the prediction, so a jump through a ledge needs no
correction.

Approaches not taken: switching the collision layer of who jumps (every game would write it, and it breaks with two ledges
above each other), and testing only the direction of the speed (a slow body that reaches halfway into the platform is then
thrown up onto it).

## Collision events

A pair of entities starts to touch and stops; contact points come and go in between and are not reported. Jolt calls from
several threads, so the contacts are collected and sorted: the order does not depend on the threads. The hardest point of a step
gives `speed` and `impulse`. The impulse is Jolt's estimate for the two bodies alone, before the solver runs.

Jolt forgets the contacts of sleeping bodies. A pair whose bodies both sleep still counts as touching.

## Sleeping

When a floor is removed, moved by game code, or its belt starts, whatever sleeps on it wakes up. A body that falls asleep
writes its last pose back, and one that is asleep costs no write.

## Left out, and why

| Of Jolt | Why |
|---|---|
| Buoyancy (`ApplyBuoyancyImpulse`) | `me.water` floats bodies on its real waves |
| Changing gravity during play | clients predict with the project's gravity; `GravityScale` and `AddForce` do it for bodies |
| Sensors | zones (`Collider.trigger`) |
| Collision groups and sub groups | layers, and `Collider.ignore` |
| Closest-point query | wanted by few games; an overlap and a cast answer most of the questions |
| Back-face modes and triangle numbers of hits | nothing in the engine has a use for them yet |
| Contact events on clients, contacts of characters | see above; a character's `grounded` and zones cover the common cases |
| Separate linear and angular drive of a kinematic body | a kinematic body follows its `Transform` |
| Number of physics threads | stays at 2 to 9 (by the CPU): map instances already run in parallel |
| Mass or inertia per contact (dominance) | easy to misuse, breaks stacks; heavier bodies or more iterations instead |
| Jolt's own state recorder, debug renderer | the engine has History, and the scene view draws colliders |

## For whoever changes this next

- `BodySettings.cpp` turns components into Jolt values: `massOf` and `applyMass` work on a living body, for shapes that change.
- `ContactRules.cpp` listens to contacts. `entityOf(body, subShape)` says whose collider a part of a body is; surfaces, events and
  queries all go through it.
- `ShapeQueries.cpp` has the queries that collect hits. `JoltPhysicsWorld.cpp` only calls these three.
