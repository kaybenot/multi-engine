# Deferred Rendering

A second render path for the [Universal Render Pipeline](package:me.render.universal): **Deferred**. Lit opaque materials no longer light themselves while they are drawn. They write their surface into a **G-buffer**, and one full-screen pass lights every pixel of it once. The lighting is the forward path's own: the same light clusters (point, spot, area and particle lights), the same shadow maps of the sun and of local lights, the same sky, clouds, ambient occlusion, reflections, contact shadows and screen-space GI, and the same shading function (`meShadeLit`). A surface therefore looks the same in both paths.

## Turning it on

1. Enable the package in the **Package Manager** (it is off by default; it only exists in game clients and the editor).
2. Project Settings → Rendering → **Render path** → *Deferred* (`"renderPath": "deferred"` in `ProjectSettings/Rendering.json`).

Without the package the setting stays in the project, the settings page warns, and the scene is lit with Clustered Forward. Switching back and forth needs no reimport.

## What is deferred and what is not

| Drawn into the G-buffer and lit by the lighting pass | Lit forward, as before, after the lighting pass |
|---|---|
| the default material | transparent materials (sorted, blended) |
| **Lit** shader graphs that are opaque (also alpha-clipped, two-sided, normal-mapped, vertex-animated, skinned) | **Unlit** shader graphs (including custom lighting built from the Lighting nodes) |
| | graphs with a custom depth test (other than *Less* / *Less Equal*) or without depth write |
| | terrains, water, particles (VFX Graph outputs), the error material, the editor grid |
| | every view with **MSAA** (a G-buffer has one sample per pixel): use TAA, SMAA or FXAA instead |

Forward and deferred surfaces share one depth buffer, so they hide each other correctly. The sky, the aerial perspective, fog, transparent objects and post-processing run after the opaque objects exactly as in Clustered Forward. Renderer features keep their injection points; *BeforeOpaque* features run before the G-buffer pass, *AfterOpaque* features after the forward opaque pass.

Shader graphs get their G-buffer stage (`psGBuffer`) when they are compiled. Graphs compiled by an older engine have none and stay forward until they are reimported (the editor recompiles every graph when the engine's shader library changes, which this package's version of it does).

## The G-buffer

| Target | Format | Contents |
|---|---|---|
| 0 | RGBA8 | base color (sRGB-encoded), ambient occlusion |
| 1 | RGBA16F | normal (octahedral), smoothness, metallic |
| 2 | RGBA16F | emission (HDR), coverage + editor selection |
| depth | D32F | the camera's own depth buffer (positions are rebuilt from it) |

20 bytes per pixel besides the depth: about 41 MB at 1920 × 1080, in transient textures the render graph reuses for other passes later in the frame. What a surface loses on the way: base colors are clamped to 0..1 (forward lights brighter-than-white albedo as it is), normals keep about 0.1°, smoothness and metallic 1/2048, emission the precision of a half float (up to 65 000).

## When to use it

Deferred lights each pixel once, however many surfaces were drawn over it, and keeps the cost of the shading separate from the cost of the geometry. It helps in scenes with **much overdraw of lit opaque geometry** under many lights and **without a depth prepass**: with 24 walls behind each other and 256 lights, an RTX 3070 needs 2.5 ms instead of 10.2 ms for a 1920 × 1080 frame. In ordinary scenes with a prepass it is between even and 16% slower there. Clustered Forward stays the default because it has no G-buffer memory and bandwidth, works with MSAA and with every material, and is as fast or faster in scenes with little overdraw (and the depth prepass, on with SSAO, SSR, SSGI or contact shadows, already removes much of the overdraw for forward). Measure both in your scenes: Window → Analysis → Profiler shows the passes' GPU time, the Frame Debugger the *Deferred* group (G-Buffer, Deferred Lighting) and its three textures.

## For package authors

The render path is a **lighting path** (`me/render/LightingPath.h` in me.render.universal): a package registers a `LightingPathType` for a `RenderPath` in `LightingPathRegistry` while it is loaded, and every `SceneRenderer` whose render path names it lets it draw and light the opaque items whose shader has a G-buffer stage. The G-buffer layout is a contract of the shader library (`shaders/lib/me_gbuffer.slang`); the C++ mirror of its packing is `me/render/deferred/GBuffer.h`. Design and decisions: the design note `docs/design/deferred-rendering.md` in the engine's repository.
