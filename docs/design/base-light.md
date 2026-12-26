# Base light: where a surface takes the light of its surroundings from

Status: done (package ABI 68). What plugs into it: [reflection probes](reflection-probes.md) (ABI 72), [lightmaps](lightmaps.md) (ABI 76) and [light probes](light-probes.md) (ABI 77, [adaptive](adaptive-probes.md) since ABI 81), which also light generated worlds and prefabs (ABI 82). [Live light](live-light.md) (ABI 87) takes its place on opaque surfaces while it runs. This note is about the place they share.

## 1. The problem

Light reaches a surface in two ways: from the lights drawn this frame (the sun, lamps), and from everything around it. The second part was the sky or the `AmbientLight`, asked for in five places (materials, screen-space GI, fog, water, particles), each with its own call. Every source of baked light would have had to be added to all of them, in forward and in deferred lighting, and nothing said which of two sources wins, so light could be counted twice.

## 2. The decision

`shaders/lib/me_baselight.slang` is the only place that chooses. The first source that knows something wins:

1. **the object's own record** (`DrawItem::light`): what a bake or light probes found for this object,
2. **the place** (probes placed in the world), for every surface and for the air: the functions ask [light probes](light-probes.md) by position,
3. **the sky** or the `AmbientLight`.

| Function | Used by | Later sources |
|---|---|---|
| `meBaseIrradiance(light, position, normal)` | materials (`meIndirectDiffuse`, `meShadeLit`), forward and deferred | lightmaps, light probes |
| `meBaseRadiance(light, position, direction)` | screen-space GI, for directions the screen says nothing about | the same |
| `meBaseAverage(position)` | fog; what scatters light evenly | light probes |
| `meBaseReflection(light, position, normal, r, roughness)` | materials, where screen-space reflections found nothing | reflection probes (done) |
| `meBaseComplete(light)` | screen-space GI: does the light hold the still surroundings already? | set by each source |
| `meBaseSource(light, position)` | the Light Sources view | a number and a color per source |

Water, particles and terrain call the same functions without a record (`ME_OBJECT_LIGHT 0`), which saves a storage buffer: WebGPU allows 8 per stage and lit materials now use all 8.

### Considered and left out

- **Each source as a shader variant.** Fewer branches, but every material would be compiled once per combination, and objects with different sources could not share a draw.
- **A second G-buffer target for the light, always.** Costs memory and bandwidth in every scene, also in those without baked light, and does nothing for forward.
- **Baked light written into the emission target** (as many deferred renderers do). Screen-space GI could then not tell it from emission, so it could not leave out what is baked.

## 3. Data per object, without more draws

`SceneInstance` stays 64 bytes. The tint went from four floats to RGBA8, which freed 12 bytes: 4 hold `light`, 8 are spare. `light` is per-instance data like the tint, so objects with different light stay one draw.

`light` = the record's first row + 1 in the frame's data buffer (frame set binding 25, shared with `MaterialValues`), 0 without one; the top bit says "marked for baking, not baked yet" for the editor. A record's row 0 is `source, complete, strength`; the rest belongs to the source. Items that point to the same `SurfaceLight` share a record.

The one source so far is `SurfaceLightSource::Harmonics` (L0 and L1 of the irradiance, 5 rows): light that is the same over the whole object and depends on the direction, which is what probes sampled for an object give.

## 4. Passes that see only the screen

Deferred lighting and screen-space GI work from the screen and do not know the object. When an item has a record and one of them runs, the pass **Surface Lights** draws the opaque items again over the finished depth into an RGBA16 uint target: `light` and the place in the lightmap (`uv`). Batches without a record are skipped (their pixels keep 0 = none). It uses each material's own vertex stage, so moving vertices match. With MSAA the target is multisampled and screen-space GI gets sample 0.

Without records the pass does not exist and the shaders do not read its texture (`meSurfaceLightsDrawn`), so a scene without baked light pays for no pass.

Not done: writing the same values during the prepass or the G-buffer pass, as one more target. That saves the second drawing of the geometry, but adds a target to the pipelines of every material. Worth deciding with measurements from a scene that is mostly lightmapped.

The pass's pipelines are made the first time an object with a record is drawn, not in the warm-up at start: today no project has such objects. The first package that brings baked light should add them to the warm-up (`SceneRenderer::prewarmEngine`).

## 5. Screen-space GI on top, never twice

- **Not complete** (the sky, probes sampled for an object, a prefab's bake): screen-space GI brings the near surroundings with their occlusion, the base light fills the directions the screen says nothing about. As it was with the sky.
- **Complete** (a lightmap): the base light holds the still objects, their bounces and occlusion. A sample on a surface that is complete too is left out: what is between them is baked. Samples on other surfaces (what moves) cover their part of the hemisphere and bring their light. With nothing moving in view the result is the base light itself.

What this does not know: light a moving object *takes away* from surfaces further off, and a baked object that was moved after the bake.

| Surface | Base light | Screen-space GI adds |
|---|---|---|
| still, with a lightmap | its lightmap (complete) | what moving objects change |
| from a prefab with its own bake | the bake × today's sky and sun | everything near |
| moves (characters) | light probes, sampled for the object | everything near |
| generated terrain | the sky | everything near |
| glass, particles, fog, water | light probes at the place | nothing |
| no data | the sky | everything near |

Without screen-space GI: the base light × ambient occlusion.

## 6. Light modes

Every light has a mode (`LightMode`), which counts only while the world shows baked light (`SceneLighting::baked`, set by the package that brings it, from its `ExtensionType::collect`):

| Mode | Direct light | Bounced light | Shadows |
|---|---|---|---|
| Live | drawn | screen-space GI | drawn |
| Mixed | drawn | in the bake | drawn |
| Baked | in the bake | in the bake | in the bake |

Without a bake every light is live, so a scene looks right before its first bake. A baked sun leaves surfaces, fog and shadow cascades; the sky keeps its sun disc and its color, and water its highlight. Lightmaps bring the shadows of still objects for Mixed lights: beyond the shadow distance, and for lamps without a shadow map.

## 7. What gets baked

`lightBakingOf(world, entity)` answers for the bake and for the editor's view: entities with the `Static` marker and a model get a lightmap. The component `LightBaking` changes that for one entity: *Light probes* (it shadows and bounces light but has no lightmap), *Excluded*, and `Resolution` (times the texels per meter). It is not replicated.

## 8. The Light Sources view

Scene view, draw mode *Light sources*: the picture in gray, colored by what `meBaseSource` says; stripes over what is marked for baking and has no bake yet. A new source adds a number (`ME_BASE_*`), a color in `surfacelight.slang` and a row in the legend (`editor/src/SceneView.cpp`).

## 9. Adding a source

- **Per object, one value** (probes sampled on the CPU): fill a `SurfaceLight`, point `DrawItem::light` to it. No shader changes.
- **Per object, from a texture** (`SurfaceLightSource::Lightmap`, [lightmaps](lightmaps.md)): the rows hold up to four places in texture arrays with their weights. The second UV (`MeshVertex::lightUv`) goes through `meBaseLightOf` and `psSurfaceLight`.
- **Per place** (probe volumes, reflection probes): answer by position in `meBaseIrradiance` / `meBaseRadiance` / `meBaseAverage` / `meBaseReflection`, after the record and before the sky.

Tests: `render_tests --gpu <out> --base-light-only`.
