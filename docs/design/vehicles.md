# Vehicles

Cars and trucks that players drive over the network: suspension, engine, gears, differentials, anti-roll bars, hand brake,
on Jolt's `VehicleConstraint` (ROADMAP item 3). Motorcycles and tracked vehicles are the second stage.

## Decision

- **Components.** `Vehicle` on a dynamic body, `VehicleWheel` on an entity per wheel (usually the wheel's model, attached to
  the body), `VehicleState` for what everyone may know. They are flat data like every component, are replicated once, and
  are edited in the Inspector.
- **The server decides, the driver does not wait.** The client of the player who owns a vehicle simulates it with the
  same Jolt constraint from the same controls, and is corrected by the server.
- **Wheels cost no traffic.** Other clients work out how wheels roll, steer and spring from the body's movement.

## Considered for the driver's own car

| | |
|---|---|
| Interpolate it like everything else | The car answers a round trip and the interpolation delay late. Not drivable. |
| The client owns its car's physics and tells the server where it is | Feels perfect and is simple, but the client may claim anything: flying, teleporting, walls. The engine validates what clients send, so no. |
| **Predict and correct** (chosen) | At once for the driver, honest for everyone. Needs a client that can go back and simulate again. |

Rolling back the whole client world would be the general solution. A client does not have that world: other bodies are where
the server had them a moment ago. So only the driver's own vehicles are simulated on the client, among bodies that stand where
they are shown.

## How driving works

1. The client's code writes the controls into its copy of `Vehicle`. Per 1/60 s they are rounded to what travels,
   numbered, simulated, and sent in several messages each (a lost message costs nothing).
2. The server keeps the steps that arrive in order, uses them at the pace of its simulation (tick 20 Hz with 3 steps of 1/60 s
   by default; other rates work too) and holds about two steps in reserve against jitter. When a step is missing the one before goes on.
3. After its tick it answers with the state after the last used step: pose, velocities, steering, traction control, revs, gear box, wheel
   speeds (71 bytes for four wheels). A parked vehicle is told a few times and then no more.
4. The client compares with what it had after that step. When they differ it takes the server's state, simulates its later steps
   again, and blends out what is seen of the difference.

Whether steps come too early or late is in the answer; the client runs a little faster or slower until they are on time.

Measured in `vehicle_tests` with 80 ms latency, 15 ms jitter and 5 % loss: the own car has moved 2 cm 0.15 s after the
pedal, when the server has not heard of it; in 10 s of driving on flat ground no correction out of 216 answers; both sides
stop 1 mm apart. Through a stack of crates: a few corrections, the largest 2 cm.

**What is in the way.** Boxes, other cars and characters are kinematic copies on a client. For the time of the prediction those near
a predicted vehicle are lent to the simulation with their real mass and speed, so that a crate gives way instead of being a wall;
afterwards they are again where the server has them.

**What had to be exact.** Both sides start from the same numbers, so everything a vehicle feels is now replicated: `RigidBody` and
`PhysicsSurface` in full. The encoding of rotations could not express 0, so a level floor was slightly tilted on
clients and a long one was off at its ends, which kept correcting the car. It can now
(Protocol.cpp; the message format is unchanged in size but older clients read it slightly wrong, like with any other version).

**Limits.** Joints are simulated on the server only, so a trailer pulls the driver a moment late. Conveyor belts do not carry
wheels. The guess of what happens in a crash between two player-driven cars is corrected when the server's answer comes.

## Wheels on other clients

The server sends the body's Transform, as for any body, and `VehicleState` (steering, pedals, revs, gear: about 4 bytes when they change)
and per wheel 4 bits each of slip and skid. A client then casts a ray under each wheel for the spring, rolls it as fast as the
ground passes under it, and lets it lock or spin with the slip. The Transforms of all that is attached to a vehicle are not
sent: every client places it from the vehicle (`Attachment`).

40 cars with four wheels and two more attached entities, all in sight of one player, 20 Hz, B/s for each car (`vehicle_tests --only traffic`):

| | |
|---|---|
| parked | under 1 |
| driving straight | 369 |
| turning | 451 |

If the Transforms of the wheels and riders were sent, it would be 2267 and 2519. Sending rates by distance and priorities work as for everything else. The
driver's own messages are about 1.2 KB/s up and 1.8 KB/s down (messages of 21 and 91 bytes).

Wheels that are bones: `AnimationSystem` reads the wheel's `spin`, `steerAngle` and `lift` and turns the bone about the model's
axes on top of the pose, also when nothing plays. A parked car is not posed again.

## What we do differently from Jolt's defaults

- **Rest pose.** Jolt wants the suspension's length without load, and the wheel then hangs lower the lighter the car is. Here
  a wheel at rest is where it was modeled: the preload is computed from the mass the wheel carries.
- **Friction curves start above 0.** With Jolt's a rolling wheel has no grip in one step, spins, has grip in the next, and so on.
- **The cylinder's contact** is centered on the wheel. Jolt's cylinder cast returns a point at one end of its width, which pulls the car
  to the side.
- **Differentials are open** by default. Jolt's limited slip (1.4) moves all the torque back and forth between the wheels when they
  spin.
- **Traction control** (`tractionControl`), which Jolt does not have. Its automatic gear box does not shift up while the driven wheels
  slip by more than 10 %, so without it a strong car stays in first gear.
- **Friction.** A tire's grip is its own on any ground with a friction of 0.2 or more, and less in proportion below. Multiplied friction
  coefficients (0.5 is the engine's default) would make every car slide on default ground.
- **Characters** do not stop a car: it pushes them away and keeps its speed.

Anti-lock brakes were tried and removed: a locked wheel in Jolt keeps its sideways grip, so they only made braking longer.

## What of Jolt's vehicles is not there

| | |
|---|---|
| `MotorcycleController`, `TrackedVehicleController` | the second stage |
| Suspension and steering axes that are not upright, wheel camber and toe, a suspension force point | visible only in simulators; the Inspector would get 15 more numbers. Can be added to `VehicleWheel` when a game needs it |
| Curves for torque and tire friction with any points | `peakRpm` with the shares at both ends, and `grip` / `sideGrip`, cover the shapes games use |
| Ray and sphere wheels | one cast with a cylinder for all; on 40 cars it does not show |
| Gravity override, wheel callbacks | nothing asked for them |

## Files

`core/include/me/physics/VehicleComponents.h` (components), `packages/me.physics/src/Vehicles.*` (Jolt), `src/VehicleNet.*`
(network), `editor/VehicleEditor.*`, `Managed/Vehicles.cs`, `tests/VehicleTests.cpp`, `Samples~/TestDrive`;
`packages/me.animation/src/WheelBones.cpp`.
