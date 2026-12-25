# Ground made of pieces

Status: **implemented 2026-12-25** (`packages/me.physics/src/GroundSeams.cpp`, `tests/GroundSeamTests.cpp`). Package `me.physics`.

A road or a generated landscape is rarely one mesh: it is made of pieces that lie side by side. Wheels that roll fast from one
level piece onto the next were thrown into the air at the seam.

## The cause

Jolt smooths the edges between the triangles of one shape: an edge that two triangles share and that is flat does not push
sideways (an *inactive* edge), and `RigidBody.smoothContacts` (Jolt's enhanced internal edge removal) finishes the job for fast
bodies. An edge that only one triangle has is always active, since for all Jolt knows it is the rim of a cliff. The border of
a mesh is made of such edges, also when another mesh goes on right behind it, and so is the border of a terrain. The enhanced
removal does not help either: it compares the hits of one pair of bodies and never sees the neighbour.

A wheel that comes at 40 m/s covers 67 cm in a step, meets the border from the side before it stands on it, and gets a push up
as from a curb. Measured with a 35 cm wheel or ball over tiles of 16 m, all at the same height, with `smoothContacts`:

| Ground | Speed upwards at a seam, before | After |
|---|---|---|
| Mesh tiles, 40 m/s | 9 to 21 m/s, up to 7.6 m high | 0.000 |
| Terrains side by side, 40 m/s | the same | 0.000 |
| One large mesh | 0.000 | 0.000 |
| A character running at 12 m/s over mesh tiles | hops 37 mm, slows to 11.3 m/s | level, 12.0 m/s |

The engine's own vehicles were never affected: they look for the ground with casts, not with colliding wheels.

## Decision

- **`Collider.seamless`: the ground goes on past the border of this mesh.** The game says it, because only the game knows: the
  same border is a cliff in one place and a seam in the next. It is replicated, since clients move their own character.
- **Terrains need no option.** A map's terrains are ground, and lie side by side. At the rim of the last one a body simply
  rolls over and falls.
- **Only the border changes.** Edges inside a mesh keep working as before, so a curb or a ledge belongs inside a piece.
  A border that a body hits from the side (steeper than 45° against the piece's surface, and really moving into it) still
  stops it: a piece a meter higher than its neighbour is a wall.

## Approaches considered

- **Asking the neighbour.** For a hit on a border, look for another piece there. Exact, but a query per contact, it depends on
  whether the neighbour is loaded yet, and pieces that differ by a millimeter need a tolerance anyway.
- **Making one shape of all pieces.** The pieces stream in and out; building a shape again for every change is what games with
  large worlds must avoid.
- **Marking border edges inactive in Jolt.** Needs a patch of Jolt's mesh format, and is not enough: an inactive edge turns the
  push up, but its contact point stays at the edge, ahead of the wheel, and a spinning wheel climbs it.
- **Leaving it to games** (overlapping skirts, casts instead of wheels). That is what games had to do until now.

## How it works

`PhysicsSystem::SetSimCollideBodyVsBody` lets the engine stand between collision detection and the solver. For a pair with
a seamless piece, `SeamCollector` looks at every hit. When the nearest feature is a border edge or corner of the triangle,

1. the push goes along the triangle's normal instead of away from the edge, and
2. the contact point moves to the point of the body that is nearest to the triangle's plane. It is not left at the edge: for a wheel
   that would be a point ahead of its axle.

Hits on anything else pass through as they are, and pairs without a seamless piece take Jolt's own path.

**Which edges are the border** is found once, when the shape is built. Vertices at the same place are welded first (importers
split them where the normal or the UV changes, which also made real edges of flat ones inside a mesh). An edge is on the border
when only one triangle has it, counting both sides of a two-sided surface as one. The result for three edges and three corners fits in
the 5 bits of a triangle's material index, which the engine does not use, so shapes take no more memory. Terrains know their
border from the sample's coordinates.

**Characters** look for the ground themselves, outside the simulation's step. `ContactRules::OnContactValidate` leaves out
a border that is ahead of the character and at most 2 cm above its feet; the character then steps onto the surface behind it.

Nothing about it is random or depends on the order of threads, so the simulation stays deterministic.

## Limits

- Pieces should meet within about a centimeter. Skirts (walls hanging down from the border to hide gaps) do not belong in the
  collision mesh: with them the border is at their lower end and the visible seam is an inner edge.
- A fast wheel or ball needs `smoothContacts` for the edges *inside* a mesh, with or without this. What is left there is
  Jolt's: near the corner of a triangle a body can still hop, mostly by millimeters.
- Convex hulls have no border, so the option does nothing for a hull or for a mesh on a dynamic body.
