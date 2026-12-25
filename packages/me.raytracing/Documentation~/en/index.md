# Ray Tracing

Rays through a scene on the graphics card, and a **path tracer** on top of them. It answers one question: how much light arrives at a point, after bouncing off everything around? Light baking builds on it.

The package is for engine and package programmers (C++). It adds no components, windows or C# types yet, and it does not change how a game looks.

## Graphics cards

| | How rays are traced |
|---|---|
| Vulkan with ray tracing units (NVIDIA RTX, AMD RX 6000 and later, Intel Arc) | in hardware (Vulkan ray queries) |
| Every other card, the Compat tier, WebGPU | through the scene's own tree, in a compute shader |

Both give the same light. The log says which one a device has: `ray tracing on`, or `off` and why.

## Tracing light

```cpp
#include "me/raytracing/RayTracer.h"
using namespace me::raytracing;

std::string error;
auto tracer = PathTracer::create(device, shaderDirectory, PathTracer::Choice::Auto, &error);

RaySceneDesc desc;                       // what light travels through
desc.materials.push_back({.baseColor = {0.8f, 0.8f, 0.8f}});
desc.meshes.push_back({.positions = positions, .indices = indices});
desc.instances.push_back({.mesh = 0, .materials = {0}});
desc.lights.push_back({.type = RayLight::Type::Point, .position = {0, 3, 0}, .color = {5, 5, 5}});
desc.sky = {{0.5f, 0.7f, 1.0f}, {0.8f, 0.8f, 0.8f}, {0.2f, 0.2f, 0.2f}};

RaySceneData data;                       // no GPU needed: any thread
buildRayScene(desc, {.trees = tracer->needsTrees()}, data, &error);
auto scene = tracer->createScene(std::move(data), &error);

std::vector<Receiver> receivers = {{.position = {0, 0, 0}, .kind = Receiver::Kind::Surface, .direction = {0, 1, 0}}};
auto job = tracer->createJob(scene, receivers, {.samples = 512, .bounces = 8}, &error);

// once a frame; it never waits for the graphics card
if (job->update()) use(job->results());
```

A receiver is a **surface** (a point and its normal), a **probe** (a point in the air) or a **ray** (what is seen in one direction). The result holds the light, where it comes from, how much of the sky is seen, how much noise is left, and whether the point lies inside a wall (`back` near 1).

## Settings

| `TraceSettings` | Default | |
|---|---|---|
| `samples` | 256 | paths per receiver; four times as many halve the noise |
| `bounces` | 8 | surfaces a path visits at most |
| `lightCandidates` | 16 | lights compared at every place; more means less noise with many lamps |
| `portionMs` | 8 | GPU time taken at once: lower keeps the editor or game smoother, higher finishes sooner |

None of them has an upper limit. `RayBuildSettings::textureSize` (256) is the size materials' textures get: raise it when the shape of cut-out leaves matters.

## What it leaves out

Light is diffuse: mirrors and glossy metals reflect like painted surfaces of their color. Glowing surfaces of any size light their surroundings; a picture that glows only in a few spots of a large surface takes more samples.

How it works: `docs/design/ray-tracing.md` in the engine repository.
