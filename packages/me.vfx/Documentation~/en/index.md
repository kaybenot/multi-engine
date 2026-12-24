# Visual Effects (VFX Graph)

GPU particles built from nodes: from a few sparks to rain that splashes, explosions with debris trailing smoke and thousands of fireflies that each really light the scene. An effect (`.vfx`) is edited in the **VFX Graph** window, the editor compiles it to Slang/SPIR-V (`Library/Imported/<id>.vfxc`) and games only play it.

## How it fits the renderer

Effects are part of the clustered forward renderer ([Universal Render Pipeline](package:me.render.universal)), not a separate system drawn at the end:

| When in the frame | What |
|---|---|
| once per frame (compute, before the views) | **simulation**: spawn (the count comes from the CPU), Initialize, Update, GPU events between systems, killing and compacting the alive list |
| per view, with the light clusters | **particle lights** (Output Particle Light) are binned on the GPU into the same light clusters as Point Lights: they light everything, water and other particles included |
| shadows (main light cascades) | opaque / Alpha Clip mesh outputs with *Cast Shadows* |
| with the opaque geometry | Opaque / Alpha Clip outputs (debris as meshes) write depth like any object |
| with the transparent objects | Additive / Alpha / Premultiplied outputs and trails (Output Particle Strip), sorted with the transparent objects (by bounds center) and optionally back to front inside a system (GPU bitonic sort); soft particles and Scene Color read a copy of the scene depth / color |

Collisions with the scene depth (rain, sparks) use last frame's depth, so the simulation never waits for drawing.

All of it is this package's renderer extension: the simulation and drawing (`render/`), the kernels around every particle system (`shaders/vfx.slang`) and the VFX shader library that the kernels and every compiled effect include (`shaders/lib/me_vfx.slang`, `me_vfx_sim.slang`, `me_vfx_output.slang`), built on the renderer's own library (`me_core`, `me_lighting`, `me_fog`). The renderer only offers generic hooks: lights an extension computes on the GPU ("extension lights", read by every lit material), a pipeline layout for particle vertex sources, and its transparent sorting.

## A first effect

1. Project panel → Create → **Visual Effect** → a template (*Fire*, *Smoke*, *Sparks*, *Explosion*, *Magic Orb*, *Rain*, *Snow*, *Fireflies*, *Fountain*, *Portal*, *Trails*, *Aura* or *Simple Loop*). The VFX Graph window opens and the preview plays.
2. Entity → Effects → **Visual Effect** (or on the file: *Add to the scene*): an entity with a `VisualEffect` component.
3. Change values in the blocks; the preview recompiles a moment later. Ctrl+S saves and updates the scene.

An AI assistant creates an effect from a template with the MCP tool `vfx_create` (template and a path under `Assets/`), then puts it on an entity (`VisualEffect.asset`) or plays it from C#.

## The VFX Graph window

- **Contexts** are columns: *Event* → *Spawn* (how many particles and when, on the CPU) → *Initialize Particle* (new particles: position, velocity, lifetime, color, ...) → *Update Particle* (every frame: forces, collisions, changes over life) → *Output Particle Quad / Mesh / Strip / Light*, linked by Flow (white, top to bottom). Every *Initialize* is a particle system with its own capacity.
- **Blocks** stack inside contexts (**+ Add block**) and run top to bottom. Drag a block's title to reorder it (also into another context); its checkbox switches it off without deleting it.
- **Operators** (Space or right-click) compute values for blocks: every Shader Graph node (math, noise, textures, your Slang nodes) plus VFX ones: *Get Attribute*, *Age Over Lifetime*, *Random*, *Sample Curve / Gradient*, *Noise 3D*, *Curl Noise*, *SDF*, *Rotate 3D*, *Oscillator*, *Source Attribute*, *Scene Color*, ...
- **Blackboard**: the effect's properties (e.g. `Rate`, `Color`). Exposed ones are set per entity in the Inspector and from C# without recompiling.
- **Preview**: Play/Pause, Restart, Stop spawning (OnStop), speed, *Night* (no sun: emission and particle lights stand out), *Move* (the effect circles: world-space trails), bloom, sending events.
- Curves and gradients (*Size over Life*, *Color over Life*, ...) are edited by clicking their preview. Curves have the engine's [curve editor](editor.md#curves): each key says how the curve goes on (hold, straight line, smooth, with handles), and *Sample Curve* can repeat its curve or go back and forth.
- **Arrange** lays the graph out again (a column per system); **Note** adds a comment (double-click edits it, drag moves it).
- The canvas works like the [Shader Graph](package:me.shadergraph)'s: drag from a pin to link (drop on empty space to pick a node that fits; dragging a linked input picks its link up, a Flow input keeps its links and starts a new one), drag on empty space to box-select contexts and operators, Alt+click a link to delete it. Click a block to select it on its own; right-click it for Enable / Disable, Move up / down and Insert block above.
- Keys: Ctrl+Z/Y, Ctrl+C/X/V/D (blocks copied alone are pasted into the selected context), Ctrl+A, Delete, F (frame all / selection), Space (add a node), middle or right drag pans, the wheel zooms.

## Blocks

| Category | Blocks |
|---|---|
| Spawn | Constant Spawn Rate, Single Burst, Periodic Burst, Variable Spawn Rate, Spawn Over Distance |
| Attributes | Set Attribute (any attribute: Set / Add / Multiply / Blend), Set Custom Attribute, Set Lifetime / Color / Size / Angle / Velocity Random, Velocity from Direction & Speed |
| Position | Sphere, Box, Cone, Circle, Line, Torus, Sequential (volume or surface, optional velocity from the center), **Mesh** (on the triangles of a model asset or of the entity's own model - skinned characters included, so an aura follows the animation) |
| Forces | Gravity, Force, Linear Drag, Turbulence, Vortex, Attractor, Conform to Sphere, Speed Limit |
| Collision | Plane, Sphere, Box, Depth Buffer (bounce, friction, optional death), Kill (Shape), Kill (Condition) |
| Life | Size / Alpha / Color over Life, Attribute over Life, Speed over Life, Flipbook Player |
| GPU events | Trigger Event on Die / Rate / Always / Collide: particles are born in another system (sub-emitters: debris with smoke, splashes) |
| Output | Multiply Size / Color, Camera Fade, Set Pivot, Orient to Velocity |

Outputs: quads (facing the camera, along the velocity, horizontal, vertical, at an angle), flipbooks, soft particles, circle shapes, lit or unlit; meshes (opaque ones cast shadows); **strips** - a ribbon through every particle's last positions (projectile trails, sword swings, comets: *Points*, *Sample Interval*, *Trail Time*, *Width*, *Taper*, *Fade*); particle lights (lumens, range).

## Many effects at once (MMO)

- **Spawn LOD**: Initialize Particle → *LOD Distance* D: from D to 2·D away from the camera an effect spawns fewer and fewer particles, past 2·D none (the living ones finish).
- **Particle budget** (*Effect particle budget* in Project Settings → Rendering, per quality level): when more particles are alive than the budget, effects farther than 15 m spawn less until it fits; *Effect particles* and *Effect distance* scale every effect for the quality level (Low: half the particles, shorter LOD distances).
- **Instance pool**: finished one-shots and effects that left the view are parked and reused by the next effect of the same asset (no GPU allocations during combat).
- Off-screen effects are not simulated (their bounds decide); the renderer statistics show alive, parked and reused instances and the budget scale.

## Far from the origin

Effects look the same hundreds of kilometers from the origin: particles and trails are kept relative to a point near the effect. Two things to know in very large worlds: a position that a graph reads or calculates in **World** space is a plain float (steps of 8 mm at 100 km), so prefer **Local** space there, and noise repeats every 8192 m.

## C#

```csharp
// server: the component replicates - every client sees the same
VisualEffects.Play(torch);                          // OnPlay
VisualEffects.SetProperty(torch, "Rate", 40f);      // an exposed property
VisualEffects.Stop(torch);                          // OnStop: particles live on

// an event with a position (a hit): a message to the clients
VisualEffects.SendEvent(sword, "Hit", position: hitPoint, color: new Vector4(1, 0.3f, 0.1f, 1));

// a one-shot effect without an entity (gone when it is over)
VisualEffects.PlayOneShot(explosion, position);
```

`SetLocalProperty` changes a value on this client only (cosmetics), `AliveParticles` returns the living particles.

## Limitations

- Only opaque mesh particles cast shadows, and only from the main light (cascades); quads and strips do not. Particles are not in the depth prepass (SSAO/SSR do not see them).
- Particle lights have no shadows; 4096 per frame by default (Project Settings → Quality → Particle lights).
- Sorting inside a system: up to 2 million particles; a system holds up to 4 million.
- Strips: up to 64 points per particle; strips are not sorted inside a system. Position: Mesh samples one mesh per system.
- Every effect is compiled three times, for the renderer's Full and Compat tiers ([Graphics](package:me.graphics)) and for WebGPU ([Graphics (WebGPU)](package:me.graphics.webgpu)). On Compat (older graphics cards) Position: Mesh reads the mesh through bound buffers instead of device addresses; effects behave the same. An effect compiled by an engine older than the Compat tier is recompiled when the editor opens the project.
