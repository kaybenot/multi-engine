# Water

Oceans, lakes and rivers, like the water system of Unity's HDRP. A [WaterSurface](api:WaterSurface) is data like everything else: put one on an entity and the Universal Render Pipeline draws it; the dedicated server computes the **same waves**, so things float exactly where players see the water.

| Type | Where | Notes |
|---|---|---|
| Ocean | everywhere, at the Transform's height | the grid follows the camera to the horizon |
| Lake | inside a box (`Size`: width, depth, length), turned by the Transform's yaw | shorter fetch: smaller waves for the same wind; calm near the edges |
| River | like a lake | `CurrentSpeed` (m/s) carries the water, its waves and floating bodies along the Transform's forward axis (-Z) |

Entity → Water → Ocean / Lake / River creates one; lakes and rivers show their box (and a river its flow) in the Scene view.

## Waves

The waves are an FFT simulation (Tessendorf) of a wind-driven spectrum: `WindSpeed` and `WindDirection` choose it, `Amplitude` scales it, `Choppiness` sharpens the crests, `Seed` picks another pattern. Three bands of 64 × 64 waves at decreasing sizes cover swell to ripples (for an 8 m/s wind the significant wave height is ~1.4 m, as the Pierson-Moskowitz spectrum says).

The amplitudes come from the seed (a PCG random generator - the same numbers everywhere), the phases are computed in double precision, and both the GPU (drawing) and the CPU (`me::WaterSimulation`: queries, buoyancy) evolve and transform the same spectrum. The clock is the server's: on clients the waves are shown at the interpolated render tick, in step with the entities.

## Looks

| Field | Does |
|---|---|
| Scattering Color | the color of deep water (light scattered inside it) |
| Absorption Distance | meters you can see into the water: clear sea ~20, a lake ~5, a muddy river ~1 |
| Smoothness | how mirror-like the surface is (reflections of the sky, clouds included, and the sun) |
| Refraction | how much the waves bend what is seen through them |
| Foam, Shore Foam | foam where the waves fold (breaking crests) and where the water meets objects and the shore |
| Caustics | light patterns on what is under the water (quality level 2+) |

The render pipeline draws the water after opaque objects and the sky (with refraction of a copy of the camera color and depth), then the aerial perspective and fog. With the camera under water the surface is seen from below (total internal reflection outside Snell's window) and everything is seen through the water. Quality level *water*: 0 = two bands, 1 = three, 2+ = a denser ocean grid and caustics.

## Game code

```csharp
// anywhere (server or client): the water at a point
if (Water.Sample(position, out var water) && water.Depth > 0)
    Log.Info($"{water.Depth:0.0} m under water, current {water.Current}");

// server: a crate that floats (Collider + RigidBody + Buoyancy)
var crate = World.Create();
World.Add(crate, new Transform { Position = new Vector3(0, 2, 0) });
World.Add(crate, new Model());
World.Add(crate, Collider.Box(new Vector3(1, 1, 1)));
World.Add(crate, new RigidBody { Mass = 300f });
World.Add(crate, new Buoyancy { Volume = 1f, Height = 1f, Drag = 300f });
```

[Buoyancy](api:Buoyancy) lifts a body by ρ·g·`Volume` times the part of `Height` under water, with drag relative to the current, every server tick. For boats, put several small buoyant bodies on a ship or sample the water at a few points in a system of your own (`Water.Sample` + `Physics.AddImpulse`).

To change the sea for everyone (a storm), change the surface's `WindSpeed` / `Amplitude` on the server: they replicate to every client.
