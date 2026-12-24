# Soft bodies: cloth, ropes, jelly and balloons

Flags, curtains, capes on a character, ropes, soft balls and balloons, on Jolt's soft bodies (XPBD: particles with
edge, bend, volume, pressure and skinning constraints).

## Decision

1. **Clients simulate what is for looks; the server simulates only what gameplay touches.** `SoftBody.simulate` says
   which, per object. The default is *Clients*: the server does nothing and sends nothing but the component.
2. **A soft body on the server is replicated as one Transform.** Every client runs its own copy of the particles and
   pulls it, as a whole, to the server's position and rotation. Vertices are never sent.
3. **Simulated vertices reach the renderer as a replacement of the mesh's vertices for one frame**, copied into the
   buffer GPU skinning already writes. Everything after that (camera, shadow maps, GPU culling, deferred, picking,
   WebGPU) draws them like an animated character. No new pipeline, no new shader.
4. **Strand hair is not added.** See the end.

The simulation is in `me.physics` (`me/physics/SoftBodies.h`; Jolt is linked into that library and nothing outside it
sees Jolt). Everything around it is a package of its own, `me.softbody`: the components, what drives the pins, the
vertices for the renderer, C#, the editor's tools.

## What is simulated where

What sending vertices would cost: a flag of 25 x 17 particles is 425 positions; at 6 bytes each and 20 updates per second
that is 51 kB/s for every client that sees it, about as much as a few hundred moving entities. A cape per player
makes it worse with the square of the player count. And nobody's gameplay depends on a fold.

| Approach | Why (not) |
|---|---|
| Server simulates, sends vertices | the cost above; pins on bones need poses the server does not compute |
| Deterministic lockstep: both simulate the same steps | needs the same inputs at the same tick on both sides; clients show other entities in the past, and the character in the future |
| **Clients simulate, server knows nothing** | the default: flags, curtains, capes, ropes between two things |
| **Server simulates, sends the body's rigid part; clients simulate their own copy around it** | things that are pushed, hit by a ray, set off a zone or lie on a scale |

**Clients.** The client's physics world only holds proxies of what it sees and never steps (prediction asks it about
shapes). Soft bodies get a second, small Jolt world next to it. Before each step it mirrors the bodies near a soft body
from the first one (the same shape objects, no copies of meshes or height fields), plus the player's own predicted
character, which the first world must not contain. So nothing about prediction, queries or zones changes, every kind of
collider works without a line for it here, and the second world does not exist until there is a soft body. Steps are fixed
(60 Hz by default) and drawing interpolates between the last two.

**The server.** The soft body is in the map's physics world: it pushes and is pushed by dynamic bodies, rays and overlaps find
it, zones notice it. After a step its Transform is the best rigid fit of the particles to their rest shape (position
and rotation), which replicates like any other. A client moves its copy towards that Transform with a velocity, and
puts it there at once when it is too far away.

**Characters** push soft bodies and are never stopped by them. A client's prediction would need the server's exact
particles to stand on one, and a wrong guess there is a rubber-banding player.

## Pins

What a particle can be held by:

- **the entity**: it keeps its place in the entity's space (a flag on its pole). An `Attachment` with a bone makes that a
  bone of a character.
- **another entity** (`attached`): the far end of a rope, the other edge of a hammock.
- **the mesh's skin** (Jolt's skinned constraints): a cape or a skirt that is part of a skinned model. Every
  particle has a distance it may move away from where the animation puts it: 0 holds it.

Which ones: for cloth and ropes made by the component, edges and corners (`pins`). For a model, what was painted in the
editor: a `.softbody` asset with points in the mesh's space and the distance each may move. Points and not vertex
numbers, so that it survives an export of the model that orders its vertices differently.

A rope does not carry anything: Jolt's constraints do not act on particles. A `Joint` of type Distance does the carrying, and the
rope between the same two entities draws it.

## Drawing

`DrawItem::vertices`: this frame's vertices of the mesh, the same count and order as it is stored with, in model space. The
renderer copies them through the frame's upload ring into the buffer that holds the skinning pass's output, and the item is from
then on what a skinned item is.

| Approach | Why (not) |
|---|---|
| A dynamic mesh per soft body (own buffers, rewritten each frame) | every pass that finds meshes by handle (GPU culling, the mesh arena, multi-draws) would need to know about buffers that change |
| Particles in a texture or buffer, moved in every vertex shader | every material and every shadow pass needs a variant; shader graphs too |
| A compute pass that expands particles to vertices | less to upload (24 instead of 36 bytes per vertex), and one more shader and per-mesh buffer. The upload of a flag is 15 kB |
| **Whole vertices, copied into the skinned buffer (chosen)** | a buffer copy exists on every backend; all later passes are shared with skinning |

A simulated particle is one position; a mesh has several vertices there (seams of UVs and normals). The package welds them once per mesh
and writes positions and smooth normals to every vertex of a particle.

Motion vectors follow the entity's Transform and not the vertices, as for skinned meshes.

## Hair

Jolt (5.7) has strand hair (`Jolt/Physics/Hair`). Not worth adding now:

- it runs on Jolt's own compute layer (Direct3D 12, Vulkan or Metal devices, or a slow CPU version for tests). It would have to
  share our RHI's device and has no WebGPU version;
- its header calls it in development and lists what is missing: wind, level of detail, collision with anything but
  convex hulls;
- the simulation is the smaller half. The engine has no strand rendering (thin lines without aliasing, hair shading, self
  shadowing) and no import of grooms.

Hair as cards or a mesh works with the skinned soft body of this note: paint the roots at 0 and the tips free.

## Limits that come from Jolt

- Soft bodies do not collide with each other, nor with themselves.
- Only particles collide, not the triangles between them: a thin pole can pass through a coarse cloth. `thickness` helps.
- A rope or cloth does not pull what holds it.

## What changed during implementation

- **Going back to its shape is shape matching, not constraints.** The first version had a particle in the middle joined to the
  whole surface. It never came to rest. Now each step pulls the particles towards the rest shape fitted to where they are
  (Mueller et al., *Meshless Deformations Based on Shape Matching*), which is stable at any firmness. `wobble` takes the motion
  out that is not the motion of a rigid body, so momentum stays.
- **Jolt's dihedral bend constraints are not used.** With low compliance on a closed surface they add energy every step, and a
  sphere of 1100 particles bursts. Bending is resisted by springs over the shared edge.
- **Mass by surface area.** Equal masses per particle make the poles of a UV sphere as heavy as its equator.
- **Iterations by pressure.** A light balloon under a high pressure explodes with a fixed number of iterations: the number needed is
  worked out from the pressure, the area and the mass of a particle, and `iterations` is the least.
- **Balloons spun by themselves.** Jolt solves the constraints of a soft body one after another along directions that change
  meanwhile, which adds a little angular momentum every step, always the same way: 1 rad/s at 300 Pa, 60 at 3000 Pa, and the
  balloon rolled off the floor. `cmake/DependenciesCore.cmake` patches Jolt to take it out again for bodies that nothing holds.
  They come to rest now, and a body at rest sleeps.
- **Shape matching runs in every step of the physics**, not once a tick. On a server of 20 ticks a second jelly sagged twice as much as
  on a client of 60 frames, and the client's copy was pulled into the floor, its underside folded in.
- **A client's copy sleeps too.** It was pulled towards the server's placement for ever, so jelly at rest still cost every client a
  full simulation: in the editor with two clients this explains 6 to 7 ms a frame (three simulations of the numbers below). Once the
  server's has not moved for a second, a copy within 5 cm of it is left alone.
- **`stretch` 0 has a little give** (5·10⁻⁸ m/N for 1 kg). With none at all and more than about 40 iterations, particles near
  the poles of a sphere shook at 70 m/s for ever.
- **A cloth starts with folds of a fraction of a millimeter.** A perfectly flat one that is held along an edge stands like a board.
- **Drawing interpolates in the entity's space**, so held points stay on their holder at any frame rate.
- **Offsets on the attached entity are in meters**, not multiplied by its scale, like the anchors of a joint.

## What Jolt has and this does not use

| | Why |
|---|---|
| Rods with bend and twist (Cosserat rods) | for plants and leaves with their own mesh skinned to them. A rope that is round needs no twist |
| Dihedral bend, volume (tetrahedron) constraints | see above; volumes need a tetrahedral mesh, which nothing here makes. Pressure and shape matching do their work |
| Strand hair | see above |

## Cost

`softbody_tests cost`, Release, a cloud machine with 4 cores, a step of 1/60 s:

| | one | several |
|---|---|---|
| Flags of 21 x 16 points, in the wind (a client) | 0.26 ms | 32: 2.8 ms |
| Ropes of the default length (a client), hanging still | below 0.01 ms | 32: 0.01 ms |
| Jelly of 1100 points (the server) | 0.5 ms | 8: 1.6 ms |
| Balloons of 1100 points at 300 Pa (the server) | 1.8 ms | 8: 5.3 ms |

While they move. A soft body at rest sleeps and costs nothing, on the server and in every copy.
