# Ray tracing on the GPU

Part 5 of the lighting plan: the ground that light baking (lightmaps, light probes, baked prefabs), and later live world-space light, stand on. This note covers the first stage: rays in the graphics API, a scene tree for graphics cards without ray tracing units, and a path tracer that is checked in scenes whose light is known on paper. Baking a real map comes next (§8).

Package: `me.raytracing` (off by default, client and editor). Code: `include/me/raytracing/RayTracer.h` is the way in.

## 1. The decision

**One path tracer, on the GPU, for everything.** It takes points ("receivers": lightmap texels, probes, pixels) and gives the light that arrives there. Who asks does not matter to it, so lightmaps, probes and reflections agree about the light of a map, and a generated world in the running game can use what the editor uses.

**Two ways to trace a ray, one shader.** Cards with ray tracing units use Vulkan ray queries. All others walk the scene's own tree in the same compute shader. Everything above "what does this ray hit" is shared, and both ways give the same triangle.

Considered and not taken:

| Approach | Why not |
|---|---|
| A CPU baker (Embree or our own) | A second tracer to keep equal to the first, 10 to 100 times slower on a gaming computer, and no use in the running game. |
| Hardware rays only | Leaves out the Compat tier, WebGPU (which has no ray tracing) and older cards. A developer without an RTX card could not bake. |
| Ray tracing pipelines (raygen, hit shaders, binding tables) | A third kind of pipeline in the RHI and in every backend. Our surfaces are one material model, so there is little to gain from sorting by shader. Ray queries work in any compute shader. |
| Distance fields, voxels, radiosity | The withdrawn probe GI traced distance fields ([shadows-gi.md](shadows-gi.md) §9): light leaked through thin walls. Triangles do not leak. |
| A path tracer library (Radeon Rays, OptiX) | Bound to one vendor, or no longer maintained, and none runs on WebGPU. |

## 2. Rays in the graphics API

`rhi::Caps::rayQuery` says whether the device can (`rayQueryReason` why not); it is for the Full tier only and needs `VK_KHR_ray_query` and `VK_KHR_acceleration_structure`. New in the RHI:

- `AccelerationStructure`, made with `Device::createAccelerationStructure`: a mesh ("bottom level", from `AccelerationGeometry`) or a scene ("top level", room for `maxInstances`).
- `CommandList::buildBottomLevel` / `buildTopLevel`, with scratch memory the caller owns, so that many small builds share one buffer.
- `ResourceType::AccelerationStructure` in resource sets, stages and accesses for the barriers around builds.
- `me_add_shaders(... file:entry:stage:full)`: a shader with only the Full variant.

WebGPU ignores the commands and reports `rayQuery = false`. The Frame Debugger lists the builds, but does not replay a frame that has them.

## 3. The scene

`buildRayScene` turns a description (meshes, instances, materials, textures, lights, sky) into the arrays the GPU reads. It needs no GPU and may run on any thread. `RayScene` then uploads and builds in steps, each submitted beside the frame.

**The tree** is a compressed eight-wide BVH (Ylitie, Karras and Laine, HPG 2017), one for every mesh and one over the instances. Built with binned surface area splits, then folded from two children per node to eight. A node takes 80 bytes and holds eight boxes in 8 bits per side; a ray reads a node and tests all eight. Compared with a plain two-wide tree that is about a third of the memory and far fewer reads, which is what limits a GPU. Its depth is limited (a balanced split takes over in degenerate scenes), so the walk's stack always suffices.

**Triangles** are tested watertight (Woop, Benthin and Wald, 2013): a ray cannot slip between two triangles that share an edge. That matters more here than in a picture: one ray in a thousand that gets out of a closed room makes a bright speck in a lightmap. WGSL has no `precise`, so on WebGPU this holds only as far as the GPU's compiler leaves the operations alone.

**Materials** are what light needs: base color, emission, coverage. Textures are resampled into the layers of one array (256 pixels a side by default, `RayBuildSettings::textureSize`), so the same shader runs without bindless textures. Alpha-clipped surfaces let rays through where the texture is empty; coverage stops a share of the rays at random.

All buffers together are eight storage buffers, which is what WebGPU guarantees a compute shader. A buffer larger than the device can bind is an error with a message, not a crash.

## 4. The path tracer

From a receiver: one lamp or the sun, picked by how much light it would give (resampled importance sampling over `lightCandidates` lights) and tested with one shadow ray; and one path into the scene, which picks a light the same way at every surface it meets, adds that surface's own glow, and ends in the sky, after `bounces` surfaces, or by chance once it has grown dim (Russian roulette).

**Glowing surfaces** are found in two ways. Paths meet wide ones by themselves. Small bright ones are picked like lamps: `buildRayScene` lists every triangle that glows in a table that gives each as often as the light it sends out (area times its material's average emission), `glowCandidates` of them are compared at every place, and one gets a shadow ray. Each way counts by how likely it was to find the point (multiple importance sampling, balance heuristic), so no light counts twice and neither way gives bright grains. The table's density is one number per material, which is how a path that meets a surface knows it. The table shares the triangles' buffer: WebGPU promises a shader eight storage buffers, and all are in use.

- **Numbers**: Sobol points, scrambled per receiver and dimension (Owen scrambling with a hash, Burley 2020). Any power of two of samples is well spread, and a job may go on where it stopped.
- **Units** are the renderer's: a lamp's intensity and falloff are those of `me_lighting.slang`, and the result for a surface is what its color is multiplied by.
- **Diffuse light only.** A metal's color counts as a painted one's, so that no light is lost. Reflections are the reflection probes' job.
- **The back of a one-sided surface gives no light**, and the share of paths that met one is part of the result. That is how a baker finds texels and probes inside walls.
- **Visibility alone** (`TraceSettings::visibility`): the share of up to four chosen lights that arrives (`RayLight::channel`), with soft shadows and without bounces. What shadow masks are made of.
- **The result** per receiver: light, its direction as spherical harmonics up to L1 (enough for directional lightmaps and probes), the share of sky, and how large the noise still is.

`TraceJob` gives the GPU one portion at a time and starts the next when it is done; `update()` never waits. The size of a portion follows the measured time (`TraceSettings::portionMs`, 8 ms by default), so the editor and the game keep drawing. Nothing is fixed: samples, bounces, candidates, portion time and texture size take any value. Many short jobs beside a game share a `RayPace` (`TraceSettings::pace`), which gives every frame its share and knows what a ray costs from the jobs before.

## 5. Tests

`raytracing_tests`, without a GPU: the tree against testing every triangle (3000 rays, 60 turned, scaled and mirrored instances), depth of degenerate trees, refused input.

With a GPU, by both ways of tracing rays:

| Scene | Light on paper | Measured |
|---|---|---|
| Closed room, walls glow with 1 and reflect half | 2 | 2.011 (2048 samples, expected noise 0.016) |
| The same, mirrored | 2 | 2.008 |
| Floor under a sky from 0.5 (horizon) to 1 (up) | 0.8333 | 0.8333 |
| Lamp of intensity 3, 2 m above | 0.7442 | 0.7442 |
| 300 lights, 8 looked at per sample | 6 | 5.983 |
| Below a sunny floor that reflects 0.8 | 0.8 | 0.8000 |
| Under black leaves with holes over a quarter | 0.25 | 0.254 |
| Under cloth that stops 0.3 | 0.7 | 0.704 |
| Glowing sign of 4 cm, 2 m above, 256 samples | 0.1273 | 0.1273 |

A room of glowing pictures, leaves and cloth, with bounces, gives the same light with and without picking them (524 288 samples: 0.4079 and 0.4089, noise 0.0004 and 0.0011).

Then a room with a window, sun, lamp, glowing sign and a plant: hardware rays and the scene tree must agree, and `--gpu <picture>` saves it. 20 000 paths of three bounces through random triangles end the same both ways.

## 6. Where it was run

On Mesa's CPU driver (lavapipe), which has ray queries: Full with hardware rays, Full with the tree and Compat with Vulkan validation, and WebGPU (Dawn). All give the same numbers. On an RTX 3070 all checks of `raytracing_tests --gpu` pass too, with hardware rays and with the tree.

Speed on an RTX 3070 (driver 616.92, Windows, December 2026; `raytracing_tests --measure`): a valley of 524,288 triangles with 20,000 bushes of 800 triangles, 1024 x 1024 lightmap texels, 64 samples, at most 4 bounces, 67 million paths. Ranges are over two runs with portions of 8 and of 50 ms; Compat ran once.

| | paths a second | the whole job | scene on the CPU |
|---|---|---|---|
| ray tracing hardware | 423 to 468 million | 0.18 to 0.22 s | 57 to 65 ms |
| the scene's own tree | 18 to 20 million | 3.4 to 3.9 s | 508 to 556 ms |
| the tree, Compat | 19 to 21 million | 3.3 to 3.6 s | 510 ms |

- Hardware is over 20 times faster here. Runs differ by about 10 %, so smaller differences mean nothing.
- A portion can be longer than asked for: with the tree up to 12.3 ms instead of 8, and 59 ms instead of 50.
- In a scene of a twentieth the size hardware needed 3 ms on the GPU, the tree 32 to 36 ms.

## 7. Changes against the first idea

- The tree is walked with a stack of node groups in registers and private memory, not in a shared buffer: simpler, and the depth limit makes it safe.
- The lights are a list, not a tree of lights. Picking among 16 random ones is unbiased with any number of lights, only noisier in a map with thousands. A light tree is an addition inside `rtLightsAt`.

## 8. Next

1. **Scene from a map**: static models, terrain and materials of a `World` (Shader Graph materials rendered into the texture layers), lights and the environment.
2. **Baking**: receivers of lightmap texels and probes in tiles, saved as they are done, re-baked only where something changed.
3. **Denoising** of lightmaps in the editor.
4. Compaction of acceleration structures, and refitting for moving objects, when live light needs them.
