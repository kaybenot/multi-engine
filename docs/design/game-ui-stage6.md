# Game UI, stage 6 (the me.ui package)

Roadmap item 12: the pointer and touch on in-game screens whose material shows the UI texture elsewhere than the mesh's UVs
say (scrolling, tiling, a bent or twirled picture), on screens whose texture is an entity's own (`MaterialValues`), and
trees of `me.vegetation` in front of a screen. Stage 5 is in [game-ui-stage5.md](game-ui-stage5.md). User documentation: the
package page (`packages/me.ui/Documentation~/en/index.md`).

## 1. Starting state

- A ray from the camera found the triangle under the pointer, and the mesh's UV there was the document's point. A Shader
  Graph can feed anything into the UV of its Sample Texture node, and then a button was pressed beside where it is seen.
- A screen whose texture came from `MaterialValues` was no screen for the pointer: only the material itself was asked.
- Trees that are entities blocked the pointer, trees of `me.vegetation` did not.

## 2. Decisions and approaches considered

**The CPU runs the material's own shader for the point under the pointer**, up to the place where it first reads the UI
texture. The UV it reads there is the document's point. What runs is the SPIR-V of the Compat tier, which every compiled
graph already has in its file for every platform, WebGPU included.

- Rejected: evaluating the graph's nodes on the CPU. It needs a second description of each of the 160 nodes that must stay
  equal to the first, and it cannot follow the code of a Custom Function node.
- Rejected: drawing the UVs into a buffer and reading it back. The answer comes frames late, and a finger needs it in the
  frame it lands.
- Rejected: a declared UV transform on the material (tiling and offset). It covers scrolling only, and somebody has to keep
  it equal to the graph.
- Nothing changes in the files: projects need no new import. It costs nothing until a pointer's ray hits a screen, and then
  one run of the shader for that point.

**The first read counts.** A material may read the texture several times (color fringes, a blur): the first one is the one
followed.

**Not known on the CPU**, and what is taken instead:

| What | Taken |
|---|---|
| differences between neighboring pixels (`ddx`, `ddy`) | 0 |
| pictures of the material's other textures (a distortion map) | the middle, 0.5 in every channel (a normal map: flat) |
| the renderer's own textures (scene color, shadows) | unknown: a UV made from them falls back to the mesh's |
| vertex colors, smoothed normals | white, the triangle's normal |
| Vertex Position of the graph | not followed: the ray meets the mesh as it is without it |

When the shader does not read the texture at the point (it is discarded there), or the UV is no number, the mesh's UV
counts, as before.

**The wrap mode of the texture property decides past 0..1.** *Repeat*: every copy is the document. *Mirror*: every other
copy is turned around. *Clamp*: the picture's edge goes on there, and that is no part of the document, so nothing is pressed.
Meshes with UVs past 0..1 follow the same rule.

**A press on a scrolling screen** stays on the copy of the texture it began on. The document moves under a resting finger,
as it does on the screen.

**From the document to the screen** (`ui_interact` and other tools that press an element by name) there is no formula: the
place is searched for on each triangle (Newton's method from a few starting places, one for the small triangles of a fine
mesh). Where the material leaves the UVs alone, the mesh's own UVs give the place at once.

**Trees of `me.vegetation` block like entities.** They are models that are no entities, so the package hands out the ones
near the pointer's ray (`ExtensionType::solids`), and the same test runs on their triangles: a leaf card blocks as a whole,
as it does on a `Model`. Grass lets the pointer through. Only plants that are drawn count, with their distance and density.

## 3. Design

- `me/rendering/ShaderTrace.h`: the interpreter. It reads a fragment stage once and then runs it for a point:
  the inputs, the frame's and the material's blocks go in, the UV of the first sample of a slot comes out. Every access is
  checked, and a run ends after two million instructions: a damaged file gives a wrong answer, never a crash.
- `me/render/SurfaceUv.h`: `MaterialSystem::surfaceUv` puts together what the shader gets (the material's block with the
  entity's own values, the instance) and `SurfaceCamera` what a camera gives it. Both can be used after the frame.
- `UiSurface::Part::shown` is the material's answer for a place on a part, `UiSurfaceHit::wrap` the wrap mode. An entity has a
  part for each of its materials that shows the document.
- `collectSurfaces` (UiRender.cpp) asks the material an entity is drawn with (`MaterialSystem::texturedMaterial`).
- `ExtensionType::solids`, implemented in `me.vegetation` (VegetationItems.cpp), used by `surfaceBlocked` (UiOcclusion.cpp).

## 4. Tests

- `render_tests --gpu`: a plane with a texture whose colors are its UVs, drawn through six materials (as it is; tiled,
  scrolled and turned; the same with the entity's own speed; twirled and bent; a Custom Function with a loop and another
  texture; world position into a sheet of pictures, 3.7 km from the origin). Every compared pixel shows the texel the CPU
  names.
- `render_tests`: the interpreter reads every fragment shader of the renderer, and damaged copies of them.
- `ui_tests`: tiling, scrolling under a held press, the three wrap modes, a bent screen both ways, a screen of two materials.
- `render_tests --gpu`: plants in the way to a place behind them, and not to one before them.
- By hand in the editor's play mode on Linux with a software renderer: two screens with one material that shifts and turns
  the UI, the second with its own document through `MaterialValues`. The mouse and `ui_interact` reach every button where it
  is seen, also in the texture's second copy. Not tried: a real graphics card, a touch screen, a browser.

## Open questions

- Grass and foliage never block the pointer.
- A distortion map is taken as flat. Reading its picture on the CPU would follow it, at the price of keeping it in memory.
