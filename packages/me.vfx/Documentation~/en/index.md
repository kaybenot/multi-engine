# Visual Effects (VFX Graph)

GPU particles built from nodes, like Unity's VFX Graph: from a few sparks to rain that splashes, explosions with debris trailing smoke and thousands of fireflies that each really light the scene. An effect (`.vfx`) is edited in the **VFX Graph** window, the editor compiles it to Slang/SPIR-V (`Library/Imported/<id>.vfxc`) and games only play it.

## How it fits the renderer

Effects are part of the clustered forward renderer ([Universal Render Pipeline](package:me.render.universal)), not a separate system drawn at the end:

| When in the frame | What |
|---|---|
| once per frame (compute, before the views) | **simulation**: spawn (the count comes from the CPU), Initialize, Update, GPU events between systems, killing and compacting the alive list |
| per view, with the light clusters | **particle lights** (Output Particle Light) go into the same light buffer as Point Lights and are binned into the clusters: they light everything, water and other particles included |
| with the opaque geometry | Opaque / Alpha Clip outputs (debris as meshes) write depth like any object |
| with the transparent objects | Additive / Alpha / Premultiplied outputs, sorted with the transparent objects (by bounds center) and optionally back to front inside a system (GPU bitonic sort); soft particles and Scene Color read a copy of the scene depth / color |

Collisions with the scene depth (rain, sparks) use last frame's depth, so the simulation never waits for drawing.

## A first effect

1. Project panel → Create → **Visual Effect** → a template (*Fire*, *Smoke*, *Sparks*, *Explosion*, *Magic Orb*, *Rain*, *Snow*, *Fireflies*, *Fountain*, *Portal* or *Simple Loop*). The VFX Graph window opens and the preview plays.
2. Entity → Effects → **Visual Effect** (or on the file: *Add to the scene*): an entity with a `VisualEffect` component.
3. Change values in the blocks; the preview recompiles a moment later. Ctrl+S saves and updates the scene.

## The VFX Graph window

- **Contexts** are columns: *Event* → *Spawn* (how many particles and when, on the CPU) → *Initialize Particle* (new particles: position, velocity, lifetime, color, ...) → *Update Particle* (every frame: forces, collisions, changes over life) → *Output Particle Quad / Mesh / Light*, linked by Flow (white, top to bottom). Every *Initialize* is a particle system with its own capacity.
- **Blocks** stack inside contexts (**+ Add block**) and run top to bottom. Drag a block's title to reorder it (also into another context); its checkbox switches it off without deleting it.
- **Operators** (Space or right-click) compute values for blocks: every Shader Graph node (math, noise, textures, your Slang nodes) plus VFX ones: *Get Attribute*, *Age Over Lifetime*, *Random*, *Sample Curve / Gradient*, *Noise 3D*, *Curl Noise*, *SDF*, *Rotate 3D*, *Oscillator*, *Source Attribute*, *Scene Color*, ...
- **Blackboard**: the effect's properties (e.g. `Rate`, `Color`). Exposed ones are set per entity in the Inspector and from C# without recompiling.
- **Preview**: Play/Pause, Restart, Stop spawning (OnStop), speed, *Night* (no sun: emission and particle lights stand out), *Move* (the effect circles: world-space trails), bloom, sending events.
- Curves and gradients (*Size over Life*, *Color over Life*, ...) are edited by clicking their preview.
- Keys: Ctrl+Z/Y, Ctrl+C/V/D, Delete, F (frame all / selection), middle or right drag pans, the wheel zooms.

## Blocks

| Category | Blocks |
|---|---|
| Spawn | Constant Spawn Rate, Single Burst, Periodic Burst, Variable Spawn Rate, Spawn Over Distance |
| Attributes | Set Attribute (any attribute: Set / Add / Multiply / Blend), Set Custom Attribute, Set Lifetime / Color / Size / Angle / Velocity Random, Velocity from Direction & Speed |
| Position | Sphere, Box, Cone, Circle, Line, Torus, Sequential (volume or surface, optional velocity from the center) |
| Forces | Gravity, Force, Linear Drag, Turbulence, Vortex, Attractor, Conform to Sphere, Speed Limit |
| Collision | Plane, Sphere, Box, Depth Buffer (bounce, friction, optional death), Kill (Shape), Kill (Condition) |
| Life | Size / Alpha / Color over Life, Attribute over Life, Speed over Life, Flipbook Player |
| GPU events | Trigger Event on Die / Rate / Always / Collide: particles are born in another system (sub-emitters: debris with smoke, splashes) |
| Output | Multiply Size / Color, Camera Fade, Set Pivot, Orient to Velocity |

Outputs: quads (facing the camera, along the velocity, horizontal, vertical, at an angle), flipbooks, soft particles, circle shapes, lit or unlit; meshes; particle lights (lumens, range).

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

- Particles cast no shadows and are not in the depth prepass (SSAO/SSR do not see them).
- Particle lights have no shadows; at most 4096 per frame.
- Sorting inside a system: up to 65536 particles; a system holds up to 4 million.
- No trails/ribbons (strips joining particles) yet: make trails with GPU events (Trigger Event Rate).
